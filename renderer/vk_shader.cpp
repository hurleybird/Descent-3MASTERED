/*
* Descent 3MASTERED
*
* The Vulkan device: programs. The renderer's shaders are written in GLSL and put together while it runs; here they are
* translated, by other threads, read back for what they name, and kept on disk. See vk_local.h.
*/
#include "vk_local.h"
#include "gameloop.h"
#include "args.h"
#include "glslang/Public/ShaderLang.h"
#include "glslang/Public/ResourceLimits.h"
#include "spirv.hpp"
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <thread>

// The translator's library was built with a later Visual C++ than some have, whose standard library holds two helpers that an
// earlier one does not. These serve where the linker finds no others.
extern "C" void* __stdcall D3StdRemove8(void* first,void* last,uint64_t value) noexcept {
    uint64_t* out = static_cast<uint64_t*>(first);
    for (uint64_t* at = out; at != last; ++at) if (*at != value) *out++ = *at;
    return out;
}
extern "C" const void* __stdcall D3StdSearch1(const void* first,const void* last,const void* wanted,size_t count) noexcept {
    const uint8_t* const end = static_cast<const uint8_t*>(last);
    for (const uint8_t* at = static_cast<const uint8_t*>(first); size_t(end-at) >= count; ++at) if (!std::memcmp(at,wanted,count)) return at;
    return last;
}
#pragma comment(linker,"/alternatename:__std_remove_8=D3StdRemove8")
#pragma comment(linker,"/alternatename:__std_search_1=D3StdSearch1")

namespace glslang { struct SpvOptions; void GlslangToSpv(const TIntermediate& intermediate,std::vector<unsigned int>& spirv,SpvOptions* options = nullptr); }

namespace vkd {

Names<Program> programs;
Names<Shader> shaders;

// ---- other threads -----------------------------------------------------------------------------------------------------

static std::vector<std::thread> workers;
static std::deque<std::shared_ptr<Work>> waiting_work[Urgencies];
static std::mutex work_lock; static std::condition_variable work_there; static bool work_over = false;

static int pressing = 0; static std::condition_variable none_pressing;   // of what a draw may come to wait for, given and not yet done

static void Worker(int least) {   // takes nothing less urgent than that: some are kept free of the long work that no one waits for
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        std::shared_ptr<Work> work; int urgency;
        {
            std::unique_lock<std::mutex> hold(work_lock);
            const auto first = [least] { int u = 0; while (u <= least && waiting_work[u].empty()) ++u; return u; };
            work_there.wait(hold,[&first,least] { return work_over || first() <= least; });
            if (work_over) return;
            urgency = first(); auto& from = waiting_work[urgency]; work = std::move(from.front()); from.pop_front();
        }
        if (!work->taken.exchange(true)) { work->run(); work->run = nullptr; }
        if (urgency <= Next) { std::lock_guard<std::mutex> hold(work_lock); if (!--pressing) none_pressing.notify_all(); }
    }
}
void FinishPressing() {
    std::unique_lock<std::mutex> hold(work_lock);
    none_pressing.wait(hold,[] { return !pressing || work_over; });
}
void InBackground(std::shared_ptr<Work> work,Urgency urgency) {
    { std::lock_guard<std::mutex> hold(work_lock); waiting_work[urgency].push_back(std::move(work)); if (urgency <= Next) ++pressing; }
    work_there.notify_all();
}

// ---- translation -------------------------------------------------------------------------------------------------------

constexpr uint32_t TranslationVersion = 6;   // raise it when what is made of a source changes: the store on disk begins anew

static void Replace(std::string& text,const char* from,const char* to) {
    const size_t length = std::strlen(from);
    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from,at+std::strlen(to))) text.replace(at,length,to);
}

// A vertex shader says how far a point is before the clip plane whether or not there is one, and Vulkan always listens: a
// constant given with the pipeline takes the plane away. Points take their size from the same place.
static std::string Prepared(GLenum type,const std::string& source,bool points) {
    std::string text = source;
    // The translator gives the functions of an extension only to the version that took them in. What the renderer writes is
    // good in the later one too.
    const size_t version = text.find("#version");
    if (version != std::string::npos) text.replace(version,text.find('\n',version)-version,"#version 450 core");
    Replace(text,"gl_VertexID","gl_VertexIndex"); Replace(text,"gl_InstanceID","gl_InstanceIndex");
    if (type != GL_VERTEX_SHADER) return text;
    // One pass lays down the depth that another compares with, and the two may be drawn by different variants.
    size_t top = text.rfind("#extension"); if (top == std::string::npos) top = text.find("#version");
    top = top == std::string::npos ? 0 : text.find('\n',top); text.insert(top == std::string::npos ? text.size() : top+(top != 0),"invariant gl_Position;\n");
    const bool clips = text.find("gl_ClipDistance") != std::string::npos;
    if (!clips && !points && dev.features.depth_clip_control) return text;
    size_t line = text.find("#version"); line = line == std::string::npos ? 0 : text.find('\n',line);
    text.insert(line == std::string::npos ? text.size() : line+1,"#define main vk_main_\n");
    text += "\n#undef main\n";
    if (clips) text += "layout(constant_id=0) const int vk_clip = 1;\n";
    if (points) text += "layout(constant_id=1) const float vk_point = 1.0;\n";
    text += "void main() {\n    vk_main_();\n";
    if (clips) text += "    if (vk_clip == 0) gl_ClipDistance[0] = 1.0;\n";
    if (points) text += "    gl_PointSize = vk_point;\n";
    if (!dev.features.depth_clip_control) text += "    gl_Position.z = (gl_Position.z+gl_Position.w)*0.5;\n";
    return text+"}\n";
}

void CompileText(GLenum type,const std::string& source,bool points,std::vector<uint32_t>& code,std::string& log) {
    const EShLanguage stage = type == GL_VERTEX_SHADER ? EShLangVertex : type == GL_FRAGMENT_SHADER ? EShLangFragment : EShLangCompute;
    const std::string text = Prepared(type,source,points); const char* string = text.c_str(); const int length = int(text.size());
    glslang::TShader shader(stage); shader.setStringsWithLengths(&string,&length,1);
    shader.setEnvInput(glslang::EShSourceGlsl,stage,glslang::EShClientVulkan,100); shader.setEnvInputVulkanRulesRelaxed();
    shader.setEnvClient(glslang::EShClientVulkan,glslang::EShTargetVulkan_1_2); shader.setEnvTarget(glslang::EShTargetSpv,glslang::EShTargetSpv_1_5);
    shader.setAutoMapBindings(true); shader.setAutoMapLocations(true); shader.setGlobalUniformBlockName("vk_loose");
    const EShMessages messages = EShMessages(EShMsgSpvRules|EShMsgVulkanRules);
    code.clear(); log.clear();
    if (!shader.parse(GetDefaultResources(),330,ECoreProfile,false,false,messages)) { log = shader.getInfoLog(); return; }
    glslang::TProgram program; program.addShader(&shader);
    if (!program.link(messages) || !program.mapIO()) { log = std::string(program.getInfoLog())+shader.getInfoLog(); return; }
    glslang::GlslangToSpv(*program.getIntermediate(stage),code);
    // Asked to begin anew: marked, in the word that names what wrote the code, so that the driver's own store does not know it either.
    static const uint32_t mark = FindArg("-vulkan-cache-anew") ? uint32_t(GetTickCount64()) : 0; if (mark && code.size() > 2) code[2] = mark;
}

// ---- the store of translated shaders -----------------------------------------------------------------------------------

struct Key { uint64_t a,b; bool operator<(const Key& other) const { return a != other.a ? a < other.a : b < other.b; } };
static uint64_t Mix(uint64_t hash,const void* data,size_t bytes) {
    const uint8_t* at = static_cast<const uint8_t*>(data);
    for (; bytes >= 8; at += 8,bytes -= 8) { uint64_t word; std::memcpy(&word,at,8); hash = (hash^word)*0x9fb21c651e98df25ull; hash ^= hash>>32; }
    for (; bytes; ++at,--bytes) { hash = (hash^*at)*0x100000001b3ull; hash ^= hash>>29; }
    return hash;
}
static Key KeyOf(GLenum type,const std::string& source,bool points) {
    const uint32_t kind[4] = {type,points,TranslationVersion,dev.features.depth_clip_control};
    return {Mix(Mix(0xcbf29ce484222325ull,kind,sizeof(kind)),source.data(),source.size()),Mix(Mix(0x84222325cbf29ce4ull,kind,sizeof(kind)),source.data(),source.size())};
}

struct Translated { std::vector<uint32_t> code; std::string log; bool ok = false; };
static std::mutex store_lock;
static std::map<Key,std::shared_ptr<Translated>> store;               // from the disk, and made since
static std::map<Key,Later<std::shared_ptr<Translated>>> under_way;
static std::map<uint64_t,std::set<std::vector<uint8_t>>> pipelines_known;
static std::vector<std::pair<uint64_t,std::vector<uint8_t>>> pipelines_new;
static FILE* store_file = nullptr,*pipelines_file = nullptr;
constexpr size_t DriverStoreMost = size_t(256)<<20;
static VkPipelineCache driver_cache = VK_NULL_HANDLE; static uint64_t driver_cache_bytes = 0;
static std::string cache_folder;

VkPipelineCache DriverCache() { return driver_cache; }

constexpr uint32_t PipelineVersion = 3;       // raise it when PipelineKey, or what fills it, changes
constexpr uint32_t StoreMagic = 0x53443356,PipelinesMagic = 0x50443356;
struct Record { uint64_t a,b; uint32_t bytes,check; };

// Reads the records of a store, stopping at one that was not written to its end, and leaves the file open to be added to.
template<typename Take> static FILE* OpenStore(const std::string& path,uint32_t magic,uint32_t version,const Take& take) {
    long good = 0;
    if (FILE* file = std::fopen(path.c_str(),"rb")) {
        uint32_t head[2] = {}; Record record;
        if (std::fread(head,1,8,file) == 8 && head[0] == magic && head[1] == version) {
            good = 8;
            std::vector<uint8_t> data;
            while (std::fread(&record,1,sizeof(record),file) == sizeof(record) && record.bytes < (64u<<20)) {
                data.resize(record.bytes);
                if (std::fread(data.data(),1,data.size(),file) != data.size() || uint32_t(Mix(record.a,data.data(),data.size())) != record.check) break;
                take(record,data); good = std::ftell(file);
            }
        }
        std::fclose(file);
    }
    FILE* file = good ? std::fopen(path.c_str(),"r+b") : std::fopen(path.c_str(),"w+b");
    if (!file) { Log("%s cannot be written: shaders will be made anew at each start",path.c_str()); return nullptr; }
    if (good) std::fseek(file,good,SEEK_SET);
    else { const uint32_t head[2] = {magic,version}; std::fwrite(head,1,8,file); std::fflush(file); }
    return file;
}
static void Append(FILE* file,uint64_t a,uint64_t b,const void* data,size_t bytes) {
    if (!file) return;
    const Record record = {a,b,uint32_t(bytes),uint32_t(Mix(a,data,bytes))};
    std::fwrite(&record,1,sizeof(record),file); std::fwrite(data,1,bytes,file); std::fflush(file);
}

void OpenCaches() {
    glslang::InitializeProcess();
    work_over = false; pressing = 0;
    const unsigned cores = std::max(2u,std::thread::hardware_concurrency());
    const unsigned count = std::max(2u,std::min(cores-1,12u));
    for (unsigned i = 0; i < count; ++i) workers.emplace_back(Worker,i < count/3 ? int(Next) : int(Whenever));
    cache_folder = "vulkan-cache"; CreateDirectoryA(cache_folder.c_str(),nullptr);
    static bool first = true; const bool starts = first; first = false;   // and is not the device begun anew for another window
    if (starts && FindArg("-vulkan-cache-anew")) for (const char* name : {"/shaders.bin","/pipelines.bin","/driver.bin"}) DeleteFileA((cache_folder+name).c_str());
    store_file = OpenStore(cache_folder+"/shaders.bin",StoreMagic,TranslationVersion,[](const Record& record,const std::vector<uint8_t>& data) {
        auto one = std::make_shared<Translated>(); one->code.resize(data.size()/4); std::memcpy(one->code.data(),data.data(),one->code.size()*4); one->ok = true;
        store[{record.a,record.b}] = one;
    });
    size_t known = 0;
    pipelines_file = OpenStore(cache_folder+"/pipelines.bin",PipelinesMagic,TranslationVersion<<16|PipelineVersion,[&known](const Record& record,const std::vector<uint8_t>& data) { known += pipelines_known[record.a].insert(data).second; });
    std::vector<uint8_t> data;
    if (FILE* file = starts && FindArg("-vulkan-driver-anew") ? nullptr : std::fopen((cache_folder+"/driver.bin").c_str(),"rb")) {
        std::fseek(file,0,SEEK_END); data.resize(size_t(std::max(0l,std::ftell(file)))); std::fseek(file,0,SEEK_SET);
        if (std::fread(data.data(),1,data.size(),file) != data.size()) data.clear();
        std::fclose(file);
        // It ends in the mark of the device it was made with and a check of the whole: a driver need not bear being given what was damaged.
        // What was made with a device set up otherwise is never asked for again, and would only be carried along.
        uint64_t end[2] = {}; if (data.size() > sizeof(end)) { std::memcpy(end,data.data()+data.size()-sizeof(end),sizeof(end)); data.resize(data.size()-sizeof(end)); } else data.clear();
        if (!data.empty() && end[0] == uint64_t(dev.features.mark) && data.size() > DriverStoreMost) { Log("the driver's kept pipelines have grown to %u MB, and are begun anew",unsigned(data.size()>>20)); data.clear(); }
        if (!data.empty() && end[1] == Mix(0x64726976ull,data.data(),data.size())) { if (end[0] != uint64_t(dev.features.mark)) { Log("the driver's kept pipelines are for a device set up otherwise, and made anew"); data.clear(); } }
        else if (!data.empty()) { Log("the driver's kept pipelines are damaged, and made anew"); data.clear(); }
        VkPipelineCacheHeaderVersionOne head = {};
        if (data.size() >= sizeof(head)) std::memcpy(&head,data.data(),sizeof(head));
        // Another card's, or another driver's: of no use here.
        if (head.vendorID != dev.properties.vendorID || head.deviceID != dev.properties.deviceID || std::memcmp(head.pipelineCacheUUID,dev.properties.pipelineCacheUUID,VK_UUID_SIZE)) data.clear();
    }
    VkPipelineCacheCreateInfo info = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO}; info.initialDataSize = data.size(); info.pInitialData = data.data();
    if (vkCreatePipelineCache(dev.device,&info,nullptr,&driver_cache) < 0) { info.initialDataSize = 0; vkCreatePipelineCache(dev.device,&info,nullptr,&driver_cache); }
    driver_cache_bytes = data.size();
    Log("kept from before: %u shaders, %u pipelines, %u KB of the driver's",unsigned(store.size()),unsigned(known),unsigned(data.size()>>10));
}

void SaveCaches() {
    if (!driver_cache) return;
    size_t bytes = 0; vkGetPipelineCacheData(dev.device,driver_cache,&bytes,nullptr);
    if (bytes == driver_cache_bytes || !bytes) return;
    std::vector<uint8_t> data(bytes);
    if (vkGetPipelineCacheData(dev.device,driver_cache,&bytes,data.data()) != VK_SUCCESS) return;
    const std::string path = cache_folder+"/driver.bin",fresh = path+".new";
    if (FILE* file = std::fopen(fresh.c_str(),"wb")) {
        const uint64_t end[2] = {uint64_t(dev.features.mark),Mix(0x64726976ull,data.data(),bytes)};
        const bool whole = std::fwrite(data.data(),1,bytes,file) == bytes && std::fwrite(end,sizeof(end),1,file) == 1; std::fclose(file);
        if (whole) MoveFileExA(fresh.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING);
    }
    driver_cache_bytes = bytes;
}

// What no one has begun is let be; what is being made cannot be called off, and is waited for only so long. Whether all of it is over.
bool EndWork(unsigned milliseconds) {
    { std::lock_guard<std::mutex> hold(work_lock); work_over = true; for (auto& waiting : waiting_work) waiting.clear(); }
    work_there.notify_all(); none_pressing.notify_all();
    std::vector<HANDLE> threads; for (auto& worker : workers) if (worker.get_id() != std::this_thread::get_id()) threads.push_back(worker.native_handle());
    // Below other programs' threads, one that has to end may not get to run at all where those keep every core at work, and
    // the game does not go before all its threads have.
    for (const HANDLE thread : threads) SetThreadPriority(thread,THREAD_PRIORITY_ABOVE_NORMAL);
    if (threads.size() < workers.size()) return false;
    return threads.empty() || WaitForMultipleObjects(DWORD(threads.size()),threads.data(),TRUE,milliseconds) == WAIT_OBJECT_0;
}
void LeaveWork() {
    const bool over = EndWork(1000);
    for (auto& worker : workers) if (over) worker.join(); else worker.detach();
    workers.clear();
}

void CloseCaches() {
    EndWork(INFINITE);
    for (auto& worker : workers) worker.join();
    workers.clear();
    if (driver_cache) vkDestroyPipelineCache(dev.device,driver_cache,nullptr);
    driver_cache = VK_NULL_HANDLE;
    for (FILE** file : {&store_file,&pipelines_file}) if (*file) { std::fclose(*file); *file = nullptr; }
    store.clear(); under_way.clear(); pipelines_known.clear();
    glslang::FinalizeProcess();
}

void RememberPipeline(uint64_t program_hash,const void* key,size_t bytes) {
    std::lock_guard<std::mutex> hold(store_lock);
    const uint8_t* at = static_cast<const uint8_t*>(key); const std::vector<uint8_t> held(at,at+bytes);
    if (pipelines_known[program_hash].insert(held).second) Append(pipelines_file,program_hash,0,held.data(),held.size());
}
std::vector<std::vector<uint8_t>> RememberedPipelines(uint64_t program_hash) {
    std::lock_guard<std::mutex> hold(store_lock);
    const auto known = pipelines_known.find(program_hash);
    return known == pipelines_known.end() ? std::vector<std::vector<uint8_t>>() : std::vector<std::vector<uint8_t>>(known->second.begin(),known->second.end());
}

// The same on this thread, for one that is not the game's.
static std::shared_ptr<Translated> TranslateHere(GLenum type,const std::string& source) {
    const Key key = KeyOf(type,source,false);
    { std::lock_guard<std::mutex> hold(store_lock); const auto known = store.find(key); if (known != store.end()) return known->second; }
    auto one = std::make_shared<Translated>(); CompileText(type,source,false,one->code,one->log); one->ok = !one->code.empty();
    if (one->ok) { std::lock_guard<std::mutex> hold(store_lock); store[key] = one; Append(store_file,key.a,key.b,one->code.data(),one->code.size()*4); }
    return one;
}

static bool link_ahead = false;   // VK_LinkAhead

static Later<std::shared_ptr<Translated>> Translate(GLenum type,const std::string& source,bool points) {
    const Key key = KeyOf(type,source,points);
    std::lock_guard<std::mutex> hold(store_lock);
    const auto known = store.find(key);
    if (known != store.end()) return Later<std::shared_ptr<Translated>>::of(known->second);
    const auto going = under_way.find(key);
    if (going != under_way.end()) return going->second;
    return under_way[key] = Later<std::shared_ptr<Translated>>::start(link_ahead ? Ahead : Soon,[type,source,points,key] {
        auto one = std::make_shared<Translated>();
        CompileText(type,source,points,one->code,one->log); one->ok = !one->code.empty();
        if (one->ok) { std::lock_guard<std::mutex> hold(store_lock); store[key] = one; Append(store_file,key.a,key.b,one->code.data(),one->code.size()*4); }
        return one;
    });
}

// ---- reading a translated shader ---------------------------------------------------------------------------------------

struct Read {                                      // what one stage says of itself
    struct Id { uint16_t op = 0; uint32_t at = 0; std::string name; uint32_t binding = 0,set = 0,location = 0; int builtin = -1; bool block = false,no_write = false; uint32_t array_stride = 0; bool used = false; };
    struct Member { std::string name; uint32_t offset = 0,matrix_stride = 0; int builtin = -1; bool no_write = false; };
    std::vector<uint32_t>& code;
    std::vector<Id> ids;
    std::map<std::pair<uint32_t,uint32_t>,Member> members;
    std::vector<uint32_t> variables;
    struct Function { std::vector<uint32_t> uses,calls; }; std::map<uint32_t,Function> functions;

    static std::string Text(const uint32_t* words,size_t count) { const char* text = reinterpret_cast<const char*>(words); size_t length = 0; while (length < count*4 && text[length]) ++length; return std::string(text,length); }

    explicit Read(std::vector<uint32_t>& code) : code(code) {
        if (code.size() < 5) return;
        ids.resize(code[3]);
        Function outside,*in = &outside; uint32_t entry = 0;
        for (uint32_t at = 5; at < code.size();) {
            const uint32_t words = code[at]>>16,op = code[at] & 0xffffu; if (!words) break;
            const uint32_t* const w = &code[at];
            switch (op) {
            case spv::OpName: ids[w[1]].name = Text(w+2,words-2); break;
            case spv::OpMemberName: members[{w[1],w[2]}].name = Text(w+3,words-3); break;
            case spv::OpDecorate:
                switch (w[2]) {
                case spv::DecorationBinding: ids[w[1]].binding = at+3; break;
                case spv::DecorationDescriptorSet: ids[w[1]].set = at+3; break;
                case spv::DecorationLocation: ids[w[1]].location = at+3; break;
                case spv::DecorationBuiltIn: ids[w[1]].builtin = int(w[3]); break;
                case spv::DecorationBlock: ids[w[1]].block = true; break;
                case spv::DecorationNonWritable: ids[w[1]].no_write = true; break;
                case spv::DecorationArrayStride: ids[w[1]].array_stride = w[3]; break;
                default: break;
                }
                break;
            case spv::OpMemberDecorate: {
                Member& member = members[{w[1],w[2]}];
                if (w[3] == spv::DecorationOffset) member.offset = w[4];
                else if (w[3] == spv::DecorationMatrixStride) member.matrix_stride = w[4];
                else if (w[3] == spv::DecorationBuiltIn) member.builtin = int(w[4]);
                else if (w[3] == spv::DecorationNonWritable) member.no_write = true;
                break; }
            case spv::OpTypeBool: case spv::OpTypeInt: case spv::OpTypeFloat: case spv::OpTypeVector: case spv::OpTypeMatrix: case spv::OpTypeImage: case spv::OpTypeSampledImage:
            case spv::OpTypeArray: case spv::OpTypeRuntimeArray: case spv::OpTypeStruct: case spv::OpTypePointer: ids[w[1]].op = uint16_t(op); ids[w[1]].at = at; break;
            case spv::OpConstant: case spv::OpSpecConstant: ids[w[2]].op = uint16_t(op); ids[w[2]].at = at; break;
            case spv::OpVariable: ids[w[2]].op = uint16_t(op); ids[w[2]].at = at; if (w[3] != spv::StorageClassFunction && w[3] != spv::StorageClassPrivate) variables.push_back(w[2]); break;
            case spv::OpEntryPoint: entry = w[2]; break;
            case spv::OpFunction: in = &functions[w[2]]; break;
            case spv::OpLoad: case spv::OpAccessChain: case spv::OpInBoundsAccessChain: case spv::OpCopyObject: case spv::OpArrayLength: in->uses.push_back(w[3]); break;
            case spv::OpStore: in->uses.push_back(w[1]); break;
            case spv::OpImageTexelPointer: in->uses.push_back(w[3]); break;
            case spv::OpFunctionCall: in->calls.push_back(w[3]); for (uint32_t i = 4; i < words; ++i) in->uses.push_back(w[i]); break;
            default: break;
            }
            at += words;
        }
        // What only functions that are never come to use is not used.
        std::set<uint32_t> reached = {entry}; std::vector<uint32_t> next = {entry};
        while (!next.empty()) {
            const Function& function = functions[next.back()]; next.pop_back();
            for (const uint32_t id : function.uses) ids[id].used = true;
            for (const uint32_t call : function.calls) if (reached.insert(call).second) next.push_back(call);
        }
    }
    const uint32_t* word(uint32_t id) const { return &code[ids[id].at]; }
    uint32_t pointed(uint32_t variable) const { return word(word(variable)[1])[3]; }
    uint32_t storage(uint32_t variable) const { return word(variable)[3]; }
    uint32_t constant(uint32_t id) const { return word(id)[3]; }
    uint32_t bytes(uint32_t type,uint32_t matrix_stride = 16) const {
        const uint32_t* w = word(type);
        switch (ids[type].op) {
        case spv::OpTypeBool: return 4;
        case spv::OpTypeInt: case spv::OpTypeFloat: return w[2]/8;
        case spv::OpTypeVector: return w[3]*bytes(w[2]);
        case spv::OpTypeMatrix: return w[3]*matrix_stride;
        case spv::OpTypeArray: return constant(w[3])*(ids[type].array_stride ? ids[type].array_stride : bytes(w[2]));
        case spv::OpTypeStruct: { uint32_t end = 0; const uint32_t count = (w[0]>>16)-2;
            for (uint32_t m = 0; m < count; ++m) { const auto member = members.find({type,m}); if (member != members.end()) end = std::max(end,member->second.offset+bytes(w[2+m],member->second.matrix_stride ? member->second.matrix_stride : 16)); }
            return end; }
        default: return 0;
        }
    }
    uint32_t slots(uint32_t type) const {          // locations an input or output takes
        const uint32_t* w = word(type);
        return ids[type].op == spv::OpTypeArray ? constant(w[3])*slots(w[2]) : ids[type].op == spv::OpTypeMatrix ? w[3] : 1;
    }
    char base(uint32_t type) const {
        const uint32_t* w = word(type);
        switch (ids[type].op) { case spv::OpTypeBool: return 'b'; case spv::OpTypeInt: return w[3] ? 'i' : 'u'; case spv::OpTypeFloat: return 'f';
        case spv::OpTypeVector: case spv::OpTypeMatrix: case spv::OpTypeArray: return base(w[2]); default: return '?'; }
    }
};

// Whether a declaration says where it is bound: what was not said was given a place by the translation, and stands at 0 to the renderer.
static bool SaysBinding(const std::string& source,const std::string& name) {
    const auto part = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (size_t at = source.find(name); at != std::string::npos; at = source.find(name,at+1)) {
        if ((at && part(source[at-1])) || part(source[at+name.size()])) continue;
        const size_t from = source.find_last_of(";}\n",at ? at-1 : 0);
        const std::string statement = source.substr(from == std::string::npos ? 0 : from,at-(from == std::string::npos ? 0 : from));
        if (statement.find("uniform") == std::string::npos && statement.find("buffer") == std::string::npos) continue;
        return statement.find("binding") != std::string::npos;
    }
    return false;
}

static std::map<std::vector<uint32_t>,Layouts> layouts_made;

static Layouts LayoutsFor(const std::vector<Resource>& resources) {
    std::vector<VkDescriptorSetLayoutBinding> bindings[SetCount]; std::vector<uint32_t> key;
    for (const auto& one : resources) {
        VkDescriptorSetLayoutBinding binding = {}; binding.binding = one.binding; binding.descriptorCount = 1; binding.stageFlags = one.stages;
        binding.descriptorType = one.kind == Kind::Uniform ? (one.set == SetUniforms ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) : one.kind == Kind::Storage ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER :
            one.kind == Kind::Image ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : one.kind == Kind::Texel ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[one.set].push_back(binding);
        for (uint32_t word : {one.set,one.binding,uint32_t(binding.descriptorType),uint32_t(one.stages)}) key.push_back(word);
    }
    const auto known = layouts_made.find(key); if (known != layouts_made.end()) return known->second;
    Layouts made; made.id = NewId();
    for (int set = 0; set < SetCount; ++set) {
        VkDescriptorSetLayoutCreateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; info.bindingCount = uint32_t(bindings[set].size()); info.pBindings = bindings[set].data();
        Check(vkCreateDescriptorSetLayout(dev.device,&info,nullptr,&made.sets[set]),"making a descriptor layout");
    }
    VkPipelineLayoutCreateInfo info = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; info.setLayoutCount = SetCount; info.pSetLayouts = made.sets;
    Check(vkCreatePipelineLayout(dev.device,&info,nullptr,&made.pipeline),"making a pipeline layout");
    return layouts_made[key] = made;
}

// The word that names what wrote the code is marked with what the device was made with. AMD's driver (26.12) keeps the pipelines it
// has made, on disk too, and gives one made for a device with pipeline libraries to a device without them, which it brings down.
static VkShaderModule ModuleOf(std::vector<uint32_t> code) {
    if (code.size() > 2) code[2] ^= dev.features.mark;
    VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; info.codeSize = code.size()*4; info.pCode = code.data();
    VkShaderModule module; Check(vkCreateShaderModule(dev.device,&info,nullptr,&module),"making a shader");
    return module;
}

// Gives the vertex shader's outputs their places by name, so that the fragment shader's inputs of the same names meet them.
struct Varyings { std::map<std::string,uint32_t> places; uint32_t next = 0; std::set<std::string> ungiven; std::vector<uint32_t> unread; };

// What is declared and never read need not be given, but may then not be told of as read either. To be done last: it moves what follows.
static void Untell(std::vector<uint32_t>& code,const std::vector<uint32_t>& ids) {
    if (!ids.empty()) for (size_t at = 5; at < code.size() && code[at]>>16; at += code[at]>>16) if ((code[at] & 0xffffu) == spv::OpEntryPoint) {
        size_t from = at+3; const size_t end = at+(code[at]>>16);
        const auto last = [](uint32_t word) { return !(word & 0xffu) || !(word & 0xff00u) || !(word & 0xff0000u) || !(word & 0xff000000u); };
        while (from < end && !last(code[from])) ++from;
        const auto keep = std::remove_if(code.begin()+ptrdiff_t(std::min(from+1,end)),code.begin()+ptrdiff_t(end),[&ids](uint32_t id) { return std::find(ids.begin(),ids.end(),id) != ids.end(); });
        const size_t gone = size_t(code.begin()+ptrdiff_t(end)-keep); code.erase(keep,code.begin()+ptrdiff_t(end)); code[at] -= uint32_t(gone)<<16; return;
    }
}

static void Bind(Program& program,int stage,VkShaderStageFlagBits flag,const std::string& source,Read& read,Varyings& varyings) {
    for (const uint32_t variable : read.variables) {
        const auto& id = read.ids[variable]; const uint32_t storage = read.storage(variable),type = read.pointed(variable);
        if (storage == spv::StorageClassInput || storage == spv::StorageClassOutput) {
            if (id.builtin >= 0 || !id.location) continue;
            if (flag == VK_SHADER_STAGE_VERTEX_BIT && storage == spv::StorageClassInput) {
                for (uint32_t i = 0; i < read.slots(type); ++i) { const uint32_t at = read.code[id.location]+i; if (at < MaxAttributes) { program.inputs |= 1u<<at; program.input_base[at] = read.base(type); } }
            } else if (flag == VK_SHADER_STAGE_FRAGMENT_BIT && storage == spv::StorageClassOutput) {
                if (id.used) for (uint32_t i = 0; i < read.slots(type); ++i) program.outputs |= 1u<<(read.code[id.location]+i);
            } else {
                const auto known = varyings.places.find(id.name);
                uint32_t place;
                if (known != varyings.places.end()) place = known->second; else {
                    if (flag == VK_SHADER_STAGE_FRAGMENT_BIT) {
                        varyings.ungiven.insert(id.name);
                        if (id.used) Log("program %u reads \"%s\", which its vertex shader does not give",program.name,id.name.c_str()); else varyings.unread.push_back(variable);
                    }
                    place = varyings.next; varyings.next += read.slots(type); varyings.places[id.name] = place; }
                read.code[id.location] = place;
            }
            continue;
        }
        if (storage != spv::StorageClassUniformConstant && storage != spv::StorageClassUniform && storage != spv::StorageClassStorageBuffer) continue;
        if (!id.used) continue;
        const bool block = storage != spv::StorageClassUniformConstant;
        const std::string name = block ? read.ids[type].name : id.name; const bool loose = block && name == "vk_loose";
        int found = -1;
        for (size_t r = 0; r < program.resources.size() && found < 0; ++r) if (loose ? program.resources[r].loose == stage : program.resources[r].loose < 0 && program.resources[r].name == name) found = int(r);
        if (found < 0) {
            Resource resource; resource.name = name; resource.loose = loose ? stage : -1;
            const bool said = !loose && id.binding && SaysBinding(source,name);
            resource.unit = said ? int(read.code[id.binding]) : 0;
            if (block) {
                resource.kind = storage == spv::StorageClassStorageBuffer ? Kind::Storage : Kind::Uniform; resource.bytes = (read.bytes(type)+15)/16*16;
                if (resource.kind == Kind::Storage) {
                    bool closed = true; const uint32_t count = (read.word(type)[0]>>16)-2;
                    for (uint32_t m = 0; m < count; ++m) { const auto member = read.members.find({type,m}); closed = closed && ((member != read.members.end() && member->second.no_write) || id.no_write); }
                    resource.written = !closed; program.stores = program.stores || resource.written;
                }
            } else {
                const uint32_t image = read.ids[type].op == spv::OpTypeSampledImage ? read.word(type)[2] : type; const uint32_t* w = read.word(image);
                const uint32_t dim = w[3]; const bool arrayed = w[5] != 0,many = w[6] != 0;
                resource.kind = w[7] == 2 ? Kind::Image : dim == spv::DimBuffer ? Kind::Texel : Kind::Sampler; resource.shadow = w[4] == 1; resource.integer = read.base(w[2]) != 'f';
                resource.view = dim == spv::Dim3D ? VK_IMAGE_VIEW_TYPE_3D : arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
                resource.target = dim == spv::DimBuffer ? GL_TEXTURE_BUFFER : dim == spv::Dim3D ? GL_TEXTURE_3D : many ? GL_TEXTURE_2D_MULTISAMPLE : arrayed ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
                if (resource.kind == Kind::Image) { resource.written = !id.no_write; program.stores = true; }
            }
            found = int(program.resources.size()); program.resources.push_back(resource);
        }
        Resource& resource = program.resources[size_t(found)]; resource.stages |= flag; resource.bytes = std::max(resource.bytes,block ? (read.bytes(type)+15)/16*16 : 0u);
        const auto uniform = [&](const std::string& called) -> LooseUniform& {
            for (auto& one : program.uniforms) if (one.name == called) return one;
            program.uniforms.emplace_back(); program.uniforms.back().name = called; return program.uniforms.back();
        };
        if (!block) uniform(name).resource = found;
        else if (loose) {
            const uint32_t* w = read.word(type); const uint32_t count = (w[0]>>16)-2;
            for (uint32_t m = 0; m < count; ++m) {
                const auto& member = read.members[{type,m}]; uint32_t of = w[2+m]; LooseUniform& one = uniform(member.name);
                auto& place = one.places[stage]; place.used = true; place.offset = member.offset; place.matrix_stride = member.matrix_stride ? member.matrix_stride : 16;
                one.base = read.base(of); one.count = 1;
                if (read.ids[of].op == spv::OpTypeArray) { one.count = int(read.constant(read.word(of)[3])); place.array_stride = read.ids[of].array_stride; of = read.word(of)[2]; }
                one.rows = one.columns = 1;
                if (read.ids[of].op == spv::OpTypeMatrix) { one.columns = uint8_t(read.word(of)[3]); of = read.word(of)[2]; }
                if (read.ids[of].op == spv::OpTypeVector) one.rows = uint8_t(read.word(of)[3]);
            }
        }
    }
}

static void Place(Program& program,Read& read) {   // writes the bindings that were settled on back into the code
    for (const uint32_t variable : read.variables) {
        const auto& id = read.ids[variable]; const uint32_t storage = read.storage(variable);
        if (!id.used || !id.binding || !id.set || (storage != spv::StorageClassUniformConstant && storage != spv::StorageClassUniform && storage != spv::StorageClassStorageBuffer)) continue;
        const uint32_t type = read.pointed(variable); const bool block = storage != spv::StorageClassUniformConstant; const std::string name = block ? read.ids[type].name : id.name;
        for (const auto& resource : program.resources)
            if (name == "vk_loose" ? resource.loose == (&read.code == &program.stages[1].code ? 1 : 0) : resource.loose < 0 && resource.name == name) { read.code[id.binding] = resource.binding; read.code[id.set] = resource.set; }
    }
}

// ---- variants ----------------------------------------------------------------------------------------------------------

// The renderer's switches, which stand still for a whole pass and more often for a whole flight. Those that also carry a count
// or an amount are settled only at nought.
static const struct { const char* name; bool nought_only; } Switches[] = {{"surface_prepass",false},{"scene_occlusion_enabled",false},{"scene_highlight_suppression",false},{"fog_debug",false},{"display_fog_active",false},
    {"dynamic_light_only",false},{"scene_light_faceted",false},{"scene_lamps_shared",false},{"scene_lamp_bounced",false},{"scene_lamps_off",true},{"scene_lamps_kept",true},{"scene_mover_lamps",true},{"scene_light_response",true},{"scene_shadow_softness",true},{"scene_range",false}};
constexpr int SwitchCount = sizeof(Switches)/sizeof(Switches[0]); static_assert(SwitchCount <= 16,"two bits each");

uint32_t SwitchesOf(Program& program) {
    if (!program.fixed_stale) return program.fixed;
    program.fixed_stale = false; program.fixed = 0; if (program.fragment_source.empty()) return 0;
    for (const auto& uniform : program.uniforms) if (uniform.switch_at >= 0) {
        const uint8_t* const at = program.loose[1].data()+uniform.places[1].offset; float real; int32_t whole;
        if (uniform.base == 'f') { std::memcpy(&real,at,4); whole = real == 0 ? 0 : real == 1 ? 1 : real == 2 ? 2 : -1; } else std::memcpy(&whole,at,4);
        if (whole < 0 || whole > 2 || (whole && Switches[uniform.switch_at].nought_only)) continue;
        if (uniform.switch_at == 0 && whole) return program.fixed = uint32_t(whole+1);   // only the surface is wanted: the rest is not come to
        program.fixed |= uint32_t(whole+1)<<(2*uniform.switch_at);
    }
    return program.fixed;
}

static std::string Settled(const Program& program,uint32_t fixed) {
    std::string text = program.fragment_source;
    for (const auto& uniform : program.uniforms) if (uniform.switch_at >= 0 && (fixed>>(2*uniform.switch_at) & 3u)) {
        const int value = int(fixed>>(2*uniform.switch_at) & 3u)-1; const std::string& name = uniform.name;
        if (uniform.switch_at == 0 && value) Replace(text,"if (surface_prepass != 0) return;","return;");
        const std::string line = "#define "+name+" "+std::to_string(value)+(uniform.base == 'f' ? ".0" : "")+"\n";
        // It is still declared, so that the others keep their places, and stands for its value from the next line on.
        for (size_t at = text.find(name); at != std::string::npos; at = text.find(name,at+1)) {
            const size_t begin = text.find_last_of(";}\n",at); if (text.compare(begin == std::string::npos ? 0 : begin+1,8,"uniform ")) continue;
            const size_t end = text.find('\n',text.find(';',at)); if (end == std::string::npos) break;
            text.insert(end+1,line); at = end+line.size();
        }
    }
    return text;
}

std::shared_ptr<Variant> VariantFor(Program& program,uint32_t fixed) {
    auto& variant = program.variants[fixed]; if (!variant) { variant = std::make_shared<Variant>(); variant->fixed = fixed; }
    return variant;
}

// Called by other threads: reads only what linking settled for good.
void MakeVariant(const Program& program,Variant& variant) {
    const auto done = TranslateHere(GL_FRAGMENT_SHADER,Settled(program,variant.fixed));
    if (!done->ok) { Log("ERROR a variant of program %u could not be translated: %.600s",program.name,done->log.c_str()); return; }
    std::vector<uint32_t> code = done->code,unread; Read read(code); uint64_t live = 0;
    for (size_t r = 0; r < program.resources.size(); ++r) if (program.resources[r].stages & VK_SHADER_STAGE_VERTEX_BIT) live |= 1ull<<r;
    for (const uint32_t variable : read.variables) {
        const auto& id = read.ids[variable]; const uint32_t storage = read.storage(variable),type = read.pointed(variable);
        if (storage == spv::StorageClassInput && id.builtin < 0 && id.location) {
            const auto known = program.varyings.find(id.name); if (known == program.varyings.end()) { Log("ERROR a variant of program %u reads \"%s\", which nothing gives it",program.name,id.name.c_str()); return; }
            code[id.location] = known->second; if (!id.used && program.ungiven.count(id.name)) unread.push_back(variable);
            continue;
        }
        if (storage != spv::StorageClassUniformConstant && storage != spv::StorageClassUniform && storage != spv::StorageClassStorageBuffer) continue;
        if (!id.used) continue;
        const bool block = storage != spv::StorageClassUniformConstant; const std::string name = block ? read.ids[type].name : id.name; bool placed = false;
        for (size_t r = 0; r < program.resources.size(); ++r) {
            const auto& resource = program.resources[r]; if (name == "vk_loose" ? resource.loose != 1 : resource.loose >= 0 || resource.name != name) continue;
            code[id.binding] = resource.binding; code[id.set] = resource.set; live |= 1ull<<r; placed = true;
        }
        if (placed && name == "vk_loose") for (const auto& uniform : program.uniforms) if (uniform.places[1].used) {
            bool same = false; for (const auto& member : read.members) same = same || (member.first.first == type && member.second.name == uniform.name && member.second.offset == uniform.places[1].offset);
            if (!same) { Log("ERROR a variant of program %u keeps \"%s\" elsewhere",program.name,uniform.name.c_str()); return; }
        }
        if (!placed) { Log("ERROR a variant of program %u uses \"%s\", which it does not have",program.name,name.c_str()); return; }
    }
    Untell(code,unread); variant.live = live; variant.module = ModuleOf(code);
}

struct Pending { Later<std::shared_ptr<Translated>> parts[2]; std::string sources[2]; int count = 0; };

void ShaderSource(Shader& shader) { shader.compiled = true; shader.ok = true; shader.log.clear(); Translate(shader.type,shader.source,false); }

void LinkProgram(Program& program) {
    auto pending = std::make_shared<Pending>();
    const Shader* vertex = nullptr,*fragment = nullptr,*compute = nullptr;
    for (const Shader* shader : program.shaders) (shader->type == GL_VERTEX_SHADER ? vertex : shader->type == GL_FRAGMENT_SHADER ? fragment : compute) = shader;
    program.compute = compute != nullptr; program.linked = false; program.ahead = link_ahead; program.log.clear();
    if (compute) { pending->sources[0] = compute->source; pending->parts[0] = Translate(GL_COMPUTE_SHADER,compute->source,false); pending->count = 1; }
    else if (vertex && fragment) {
        pending->sources[0] = vertex->source; pending->sources[1] = fragment->source; program.vertex_source = vertex->source;
        pending->parts[0] = Translate(GL_VERTEX_SHADER,vertex->source,false); pending->parts[1] = Translate(GL_FRAGMENT_SHADER,fragment->source,false); pending->count = 2;
    } else { program.log = "a program needs a vertex and a fragment shader, or a compute shader"; return; }
    program.pending = pending;
}

void LaySlots(Program& program) {
    for (int s = 0; s < SetCount; ++s) {
        program.slots[s].clear();
        for (const uint32_t r : program.members[s]) { const Resource& one = program.resources[r]; program.slots[s].push_back({one.unit,one.loose,one.bytes,one.target,one.waits,!one.shadow && !one.integer}); }
    }
}

void FinishLink(Program& program) {
    if (!program.pending) return;
    const auto pending = std::static_pointer_cast<Pending>(program.pending); program.pending.reset();
    for (int s = 0; s < pending->count; ++s) {
        const auto done = pending->parts[s].get();
        if (!done->ok) { program.log += done->log; Log("ERROR a shader could not be translated: %.1500s",done->log.c_str()); }
        program.stages[s].code = done->code;
    }
    if (!program.log.empty()) return;
    program.clips = pending->count == 2 && pending->sources[0].find("gl_ClipDistance") != std::string::npos;
    std::vector<std::unique_ptr<Read>> read; Varyings varyings;
    for (int s = 0; s < pending->count; ++s) {
        read.emplace_back(new Read(program.stages[s].code));
        Bind(program,s,program.compute ? VK_SHADER_STAGE_COMPUTE_BIT : s ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT,pending->sources[s],*read.back(),varyings);
    }
    // More uniform blocks than may have their places given anew by a draw go with the buffers.
    uint32_t next[SetCount] = {};
    for (size_t r = 0; r < program.resources.size(); ++r) {
        Resource& resource = program.resources[r];
        resource.set = resource.kind == Kind::Uniform && next[SetUniforms] < std::min(MaxDynamicUniforms,dev.properties.limits.maxDescriptorSetUniformBuffersDynamic) ? SetUniforms : resource.kind == Kind::Sampler ? SetTextures : SetBuffers;
        resource.waits = (resource.stages & VK_SHADER_STAGE_VERTEX_BIT ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT : 0)|(resource.stages & VK_SHADER_STAGE_FRAGMENT_BIT ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : 0)|
            (resource.stages & VK_SHADER_STAGE_COMPUTE_BIT ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : 0);
        resource.binding = next[resource.set]++; program.members[resource.set].push_back(uint32_t(r));
        if (resource.kind == Kind::Sampler || resource.kind == Kind::Texel) program.units[resource.set] |= 1ull<<resource.unit;
        if (resource.loose >= 0) program.loose[resource.loose].assign(resource.bytes,0);
    }
    program.hash = 0x70726f67ull;
    for (int s = 0; s < pending->count; ++s) {
        Place(program,*read[size_t(s)]); if (s) Untell(program.stages[s].code,varyings.unread);
        program.stages[s].hash = Mix(0x7374616765ull+uint64_t(s),program.stages[s].code.data(),program.stages[s].code.size()*4);
        program.hash = Mix(program.hash,&program.stages[s].hash,8);
        program.stages[s].module = ModuleOf(program.stages[s].code);
    }
    program.layouts = LayoutsFor(program.resources);
    GLint location = 0;
    for (size_t u = 0; u < program.uniforms.size(); ++u) {
        auto& uniform = program.uniforms[u]; uniform.location = location; location += uniform.count;
        for (int e = 0; e < uniform.count; ++e) { program.by_location.push_back({int(u),e}); program.locations[uniform.name+"["+std::to_string(e)+"]"] = uniform.location+e; }
        program.locations[uniform.name] = uniform.location;
    }
    program.varyings = varyings.places; program.ungiven = varyings.ungiven;
    static const bool plain = FindArg("-vulkan-no-variants") != 0;
    if (!program.compute && !plain && program.resources.size() <= 64) for (auto& uniform : program.uniforms) if (uniform.places[1].used && uniform.count == 1 && uniform.rows == 1 && uniform.columns == 1)
        for (int s = 0; s < SwitchCount; ++s) if (uniform.name == Switches[s].name) { uniform.switch_at = s; program.fragment_source = pending->sources[1]; }
    LaySlots(program); program.linked = true;
    PreparePipelines(program);
}

bool LinkIsDone(Program& program) {
    if (program.pending) {
        const auto pending = std::static_pointer_cast<Pending>(program.pending);
        for (int s = 0; s < pending->count; ++s) if (!pending->parts[s].ready()) return false;
        FinishLink(program);
    }
    return !program.linked || PartsAreReady(program);
}

VkShaderModule PointsModule(Program& program) {
    if (program.points) return program.points;
    const auto done = Translate(GL_VERTEX_SHADER,program.vertex_source,true).get();
    if (!done->ok) { Log("ERROR a shader for points could not be translated: %s",done->log.c_str()); return program.stages[0].module; }
    // The same names, so the same places: read it against what the program has settled on.
    std::vector<uint32_t> code = done->code,fragment = program.stages[1].code; Read read(code),other(fragment);
    Varyings varyings;
    for (const uint32_t variable : other.variables) { const auto& id = other.ids[variable]; if (other.storage(variable) == spv::StorageClassInput && id.builtin < 0 && id.location) { varyings.places[id.name] = fragment[id.location]; varyings.next = std::max(varyings.next,fragment[id.location]+other.slots(other.pointed(variable))); } }
    varyings.next = std::max(varyings.next,24u);
    for (const uint32_t variable : read.variables) {
        const auto& id = read.ids[variable];
        if (read.storage(variable) == spv::StorageClassOutput && id.builtin < 0 && id.location) { const auto known = varyings.places.find(id.name); code[id.location] = known != varyings.places.end() ? known->second : varyings.next++; }
        if (!id.used || !id.binding || !id.set) continue;
        const uint32_t type = read.pointed(variable); const bool block = read.storage(variable) != spv::StorageClassUniformConstant; const std::string name = block ? read.ids[type].name : id.name;
        for (const auto& resource : program.resources) if (name == "vk_loose" ? resource.loose == 0 : resource.loose < 0 && resource.name == name) { code[id.binding] = resource.binding; code[id.set] = resource.set; }
    }
    return program.points = ModuleOf(code);
}

void DestroyProgram(Program& program) {
    if (program.pending) FinishLink(program);
    ForgetPipelines(program);
    for (auto& stage : program.stages) if (stage.module) vkDestroyShaderModule(dev.device,stage.module,nullptr);
    if (program.points) vkDestroyShaderModule(dev.device,program.points,nullptr);
    for (const auto& one : program.variants) if (one.second->module) vkDestroyShaderModule(dev.device,one.second->module,nullptr);
    program.variants.clear();
    for (Shader* shader : program.shaders) if (--shader->uses == 0 && shader->doomed) shaders.drop(shader->name);
    program.shaders.clear();
}

// A program deleted while other threads are still at its pipelines is set aside until they are done: they cannot be called off, and a
// level's change or the game's end need not wait for what no one will draw with.
static std::vector<std::unique_ptr<Program>> leaving;
static bool Unbusy(Program& program) {
    bool over = true;
    for (auto* some : {&program.pipelines,&program.pieces}) for (auto one = some->begin(); one != some->end();)
        if (one->second.ready()) ++one; else if (one->second.drop()) one = some->erase(one); else { over = false; ++one; }
    return over;
}
void SweepPrograms() {
    for (size_t i = 0; i < leaving.size();) if (Unbusy(*leaving[i])) { DestroyProgram(*leaving[i]); leaving.erase(leaving.begin()+ptrdiff_t(i)); } else ++i;
}
static void Retire(GLuint name) {
    if (programs.get(name)->pending) FinishLink(*programs.get(name));
    leaving.push_back(std::move(programs.held[name])); programs.free.push_back(name);
    SweepPrograms();
}

void ClosePrograms() {
    for (auto& program : programs.held) if (program) DestroyProgram(*program);
    for (auto& program : leaving) DestroyProgram(*program);
    leaving.clear();
    programs = Names<Program>(); shaders = Names<Shader>(); ForgetPieces();
    for (const auto& one : layouts_made) { for (VkDescriptorSetLayout set : one.second.sets) vkDestroyDescriptorSetLayout(dev.device,set,nullptr); vkDestroyPipelineLayout(dev.device,one.second.pipeline,nullptr); }
    layouts_made.clear();
}

// ---- what the renderer calls -------------------------------------------------------------------------------------------

static GLuint GLAD_API_PTR CreateShader(GLenum type) {
    if (type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER && type != GL_COMPUTE_SHADER) { Unsupported("shader type %x",type); return 0; }
    const GLuint name = shaders.add(); shaders.get(name)->type = type; return name;
}
static void GLAD_API_PTR ShaderSourceText(GLuint name,GLsizei count,const GLchar* const* strings,const GLint* lengths) {
    Shader* shader = shaders.get(name); if (!shader) { RaiseError(GL_INVALID_VALUE); return; }
    shader->source.clear();
    for (GLsizei i = 0; i < count; ++i) if (lengths && lengths[i] >= 0) shader->source.append(strings[i],size_t(lengths[i])); else shader->source.append(strings[i]);
    while (!shader->source.empty() && !shader->source.back()) shader->source.pop_back();
}
static void GLAD_API_PTR CompileShader(GLuint name) { if (Shader* shader = shaders.get(name)) ShaderSource(*shader); }
static void GLAD_API_PTR DeleteShader(GLuint name) { if (Shader* shader = shaders.get(name)) { if (shader->uses) shader->doomed = true; else shaders.drop(name); } }
static void GLAD_API_PTR GetShaderiv(GLuint name,GLenum what,GLint* value) {
    const Shader* shader = shaders.get(name); if (!shader) { RaiseError(GL_INVALID_VALUE); return; }
    // Whether it can be translated is told when its program is linked, so that many can be translated at once.
    *value = what == GL_COMPILE_STATUS ? GLint(shader->ok) : what == GL_INFO_LOG_LENGTH ? GLint(shader->log.size()+1) : what == GL_SHADER_TYPE ? GLint(shader->type) : 0;
}
static void Copy(const std::string& log,GLsizei room,GLsizei* length,GLchar* into) {
    const size_t count = room > 0 ? std::min(log.size(),size_t(room-1)) : 0;
    if (room > 0) { std::memcpy(into,log.data(),count); into[count] = 0; }
    if (length) *length = GLsizei(count);
}
static void GLAD_API_PTR GetShaderInfoLog(GLuint name,GLsizei room,GLsizei* length,GLchar* into) { if (const Shader* shader = shaders.get(name)) Copy(shader->log,room,length,into); }
static GLuint GLAD_API_PTR CreateProgram() { return programs.add(); }
static void GLAD_API_PTR AttachShader(GLuint name,GLuint shader_name) {
    Program* program = programs.get(name); Shader* shader = shaders.get(shader_name); if (!program || !shader) { RaiseError(GL_INVALID_VALUE); return; }
    program->shaders.push_back(shader); ++shader->uses;
}
static void GLAD_API_PTR Link(GLuint name) { if (Program* program = programs.get(name)) LinkProgram(*program); }
static void GLAD_API_PTR DeleteProgram(GLuint name) {
    Program* program = programs.get(name); if (!program) return;
    if (gl.program == program) { program->doomed = true; return; }
    Retire(name);
}
static void GLAD_API_PTR GetProgramiv(GLuint name,GLenum what,GLint* value) {
    Program* program = programs.get(name); if (!program) { RaiseError(GL_INVALID_VALUE); return; }
    if (what == 0x91B1) { *value = LinkIsDone(*program); return; }   // GL_COMPLETION_STATUS_KHR
    FinishLink(*program);
    *value = what == GL_LINK_STATUS || what == GL_VALIDATE_STATUS ? GLint(program->linked) : what == GL_INFO_LOG_LENGTH ? GLint(program->log.size()+1) : 0;
}
static void GLAD_API_PTR GetProgramInfoLog(GLuint name,GLsizei room,GLsizei* length,GLchar* into) { if (Program* program = programs.get(name)) { FinishLink(*program); Copy(program->log,room,length,into); } }
static void GLAD_API_PTR UseProgram(GLuint name) {
    Program* program = name ? programs.get(name) : nullptr;
    if (name && !program) { RaiseError(GL_INVALID_VALUE); return; }
    if (program == gl.program) return;
    if (program) FinishLink(*program);
    Program* const before = gl.program; gl.program = program; dirty |= DirtyPipeline|DirtyUniforms|DirtyVertex;
    if (before && before->doomed) Retire(before->name);
}
static GLint GLAD_API_PTR GetUniformLocation(GLuint name,const GLchar* called) {
    Program* program = programs.get(name); if (!program) { RaiseError(GL_INVALID_VALUE); return -1; }
    FinishLink(*program);
    const auto known = program->locations.find(called); return known == program->locations.end() ? -1 : known->second;
}
static GLuint GLAD_API_PTR GetUniformBlockIndex(GLuint name,const GLchar* called) {
    Program* program = programs.get(name); if (!program) { RaiseError(GL_INVALID_VALUE); return GL_INVALID_INDEX; }
    FinishLink(*program);
    for (size_t r = 0; r < program->resources.size(); ++r) if (program->resources[r].kind == Kind::Uniform && program->resources[r].loose < 0 && program->resources[r].name == called) return GLuint(r);
    return GL_INVALID_INDEX;
}
static void GLAD_API_PTR UniformBlockBinding(GLuint name,GLuint index,GLuint binding) {
    Program* program = programs.get(name); if (!program || index >= program->resources.size() || binding >= MaxUniformBindings) { RaiseError(GL_INVALID_VALUE); return; }
    int& unit = program->resources[index].unit; if (unit == int(binding)) return;
    unit = int(binding); LaySlots(*program); BuffersMoved(); dirty |= DirtyUniforms;
}

// Values for a uniform, put where each stage keeps it. The components of one element stand together in the source.
static void Set(GLint location,GLsizei count,int rows,int columns,char given,const void* data) {
    if (location < 0) return;
    Program* program = gl.program; if (!program || size_t(location) >= program->by_location.size()) { RaiseError(GL_INVALID_OPERATION); return; }
    const auto& at = program->by_location[size_t(location)]; const LooseUniform& uniform = program->uniforms[size_t(at.first)];
    const uint32_t* source = static_cast<const uint32_t*>(data);
    if (uniform.resource >= 0) {
        Resource& resource = program->resources[size_t(uniform.resource)];
        if (resource.unit != int(source[0])) {
            if (source[0] >= MaxUnits) { Unsupported("texture unit %u",source[0]); return; }
            resource.unit = int(source[0]); for (auto& units : program->units) units = 0;
            for (const auto& one : program->resources) if (one.kind == Kind::Sampler || one.kind == Kind::Texel) program->units[one.set] |= 1ull<<one.unit;
            LaySlots(*program); for (auto& found : program->found) found.moment = 0;
        }
        return;
    }
    if (rows != uniform.rows || columns != uniform.columns) { RaiseError(GL_INVALID_OPERATION); return; }
    count = std::min(count,uniform.count-at.second);
    for (int stage = 0; stage < 2; ++stage) {
        const auto& place = uniform.places[stage]; if (!place.used) continue;
        uint8_t* const base = program->loose[stage].data()+place.offset+size_t(at.second)*place.array_stride;
        for (GLsizei e = 0; e < count; ++e) for (int c = 0; c < columns; ++c) {
            uint32_t words[4]; const uint32_t* from = source+(size_t(e)*columns+c)*rows;
            if (uniform.base == 'b') { for (int r = 0; r < rows; ++r) { float real; std::memcpy(&real,&from[r],4); words[r] = given == 'f' ? real != 0 : from[r] != 0; } from = words; }
            uint8_t* const into = base+size_t(e)*place.array_stride+size_t(c)*place.matrix_stride;
            if (std::memcmp(into,from,size_t(rows)*4)) { std::memcpy(into,from,size_t(rows)*4); program->loose_dirty[stage] = true; dirty |= DirtyUniforms; if (uniform.switch_at >= 0) { program->fixed_stale = true; dirty |= DirtyPipeline; } }
        }
    }
}
static void GLAD_API_PTR Uniform1f(GLint at,GLfloat x) { Set(at,1,1,1,'f',&x); }
static void GLAD_API_PTR Uniform2f(GLint at,GLfloat x,GLfloat y) { const float v[2] = {x,y}; Set(at,1,2,1,'f',v); }
static void GLAD_API_PTR Uniform3f(GLint at,GLfloat x,GLfloat y,GLfloat z) { const float v[3] = {x,y,z}; Set(at,1,3,1,'f',v); }
static void GLAD_API_PTR Uniform4f(GLint at,GLfloat x,GLfloat y,GLfloat z,GLfloat w) { const float v[4] = {x,y,z,w}; Set(at,1,4,1,'f',v); }
static void GLAD_API_PTR Uniform1i(GLint at,GLint x) { Set(at,1,1,1,'i',&x); }
static void GLAD_API_PTR Uniform2i(GLint at,GLint x,GLint y) { const GLint v[2] = {x,y}; Set(at,1,2,1,'i',v); }
static void GLAD_API_PTR Uniform3i(GLint at,GLint x,GLint y,GLint z) { const GLint v[3] = {x,y,z}; Set(at,1,3,1,'i',v); }
static void GLAD_API_PTR Uniform4i(GLint at,GLint x,GLint y,GLint z,GLint w) { const GLint v[4] = {x,y,z,w}; Set(at,1,4,1,'i',v); }
static void GLAD_API_PTR Uniform1ui(GLint at,GLuint x) { Set(at,1,1,1,'u',&x); }
static void GLAD_API_PTR Uniform1fv(GLint at,GLsizei n,const GLfloat* v) { Set(at,n,1,1,'f',v); }
static void GLAD_API_PTR Uniform2fv(GLint at,GLsizei n,const GLfloat* v) { Set(at,n,2,1,'f',v); }
static void GLAD_API_PTR Uniform3fv(GLint at,GLsizei n,const GLfloat* v) { Set(at,n,3,1,'f',v); }
static void GLAD_API_PTR Uniform4fv(GLint at,GLsizei n,const GLfloat* v) { Set(at,n,4,1,'f',v); }
static void GLAD_API_PTR Uniform1iv(GLint at,GLsizei n,const GLint* v) { Set(at,n,1,1,'i',v); }
static void GLAD_API_PTR Uniform4iv(GLint at,GLsizei n,const GLint* v) { Set(at,n,4,1,'i',v); }
static void Matrix(GLint at,GLsizei count,int side,GLboolean turned,const GLfloat* v) {
    if (!turned) { Set(at,count,side,side,'f',v); return; }
    std::vector<float> other(size_t(count)*side*side);
    for (GLsizei e = 0; e < count; ++e) for (int c = 0; c < side; ++c) for (int r = 0; r < side; ++r) other[size_t((e*side+c)*side+r)] = v[(e*side+r)*side+c];
    Set(at,count,side,side,'f',other.data());
}
static void GLAD_API_PTR UniformMatrix3fv(GLint at,GLsizei n,GLboolean turned,const GLfloat* v) { Matrix(at,n,3,turned,v); }
static void GLAD_API_PTR UniformMatrix4fv(GLint at,GLsizei n,GLboolean turned,const GLfloat* v) { Matrix(at,n,4,turned,v); }

#define ENTRY(name) {"gl" #name,reinterpret_cast<GLADapiproc>(name)}
extern const struct ObjectEntry { const char* name; GLADapiproc call; } shader_entries[] = {
    ENTRY(CreateShader),{"glShaderSource",reinterpret_cast<GLADapiproc>(ShaderSourceText)},ENTRY(CompileShader),ENTRY(DeleteShader),ENTRY(GetShaderiv),ENTRY(GetShaderInfoLog),
    ENTRY(CreateProgram),ENTRY(AttachShader),{"glLinkProgram",reinterpret_cast<GLADapiproc>(Link)},ENTRY(DeleteProgram),ENTRY(GetProgramiv),ENTRY(GetProgramInfoLog),ENTRY(UseProgram),
    ENTRY(GetUniformLocation),ENTRY(GetUniformBlockIndex),ENTRY(UniformBlockBinding),
    ENTRY(Uniform1f),ENTRY(Uniform2f),ENTRY(Uniform3f),ENTRY(Uniform4f),ENTRY(Uniform1i),ENTRY(Uniform2i),ENTRY(Uniform3i),ENTRY(Uniform4i),ENTRY(Uniform1ui),
    ENTRY(Uniform1fv),ENTRY(Uniform2fv),ENTRY(Uniform3fv),ENTRY(Uniform4fv),ENTRY(Uniform1iv),ENTRY(Uniform4iv),ENTRY(UniformMatrix3fv),ENTRY(UniformMatrix4fv),
};
extern const size_t shader_entry_count = sizeof(shader_entries)/sizeof(shader_entries[0]);

}

void VK_LinkAhead(bool ahead) { vkd::link_ahead = ahead; }
