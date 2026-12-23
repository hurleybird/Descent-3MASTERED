/*
* Descent 3MASTERED
*
* The Vulkan device under the renderer.
*
* The renderer speaks to its device through about a hundred and seventy calls, all of them held in GLAD's table of
* pointers. This device fills that table with its own: it keeps the objects and the state those calls name, and records
* Vulkan commands from them. It answers what this renderer asks and no more; a call or a format it has not been taught is
* reported by name (Unsupported), not guessed at.
*
* What is done differently from a driver for the same calls:
*  - Contents given to a buffer or a texture go into memory of their own, never waiting for the card, and are copied ahead
*    of the frame's drawing wherever the frame has not yet used what they replace, so that no pass is cut in two by them.
*  - Clears wait for the pass they open. Passes stay open across state changes, and are cut only by what must cut them.
*  - Descriptor sets are kept and found again by what they name. Loose uniforms and small blocks go through a ring.
*  - Pipelines are found by the state they are made of, kept on disk, and made ahead on the next run by other threads.
*/
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <Windows.h>
#include "volk/volk.h"
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include "VulkanMemoryAllocator/vk_mem_alloc.h"
#include "vk_device.h"
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <map>
#include <set>
#include <thread>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace vkd {

// ---- reporting ---------------------------------------------------------------------------------------------------------

void Log(const char* format,...);
// Something asked of the device that it has not been taught: said once for each text, and remembered as a GL error.
void Unsupported(const char* format,...);
// A Vulkan call that must not fail. A lost device is told apart, and ends the program with a plain message.
void Check(VkResult result,const char* what);
void RaiseError(GLenum error);
extern unsigned validation_errors;

// ---- memory ------------------------------------------------------------------------------------------------------------

constexpr uint32_t MaxColors = 8;
constexpr uint32_t MaxUnits = 48;
constexpr uint32_t MaxUniformBindings = 24;
constexpr uint32_t MaxStorageBindings = 16;
constexpr uint32_t MaxImageUnits = 8;
constexpr uint32_t MaxAttributes = 16;
constexpr uint32_t MaxDynamicUniforms = 8;

// A piece of memory that a buffer's contents stand in. Contents given anew go into another piece; this one goes back to the
// store once the card has done with the last frame that names it.
struct Backing {
    uint64_t id = 0;              // never used twice: descriptor sets are found by it
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    uint8_t* mapped = nullptr;    // null where the processor cannot reach it
    uint64_t used = 0;            // the last submission that names it
    uint64_t used_in_main = 0;    // the last submission whose drawing, not only its uploads, names it
    bool written_by_card = false;
    uint64_t stored = 0,looked = 0;   // how many memory barriers had been asked for when shaders last wrote it, and last read it
    int shelf = 0;
    struct View { VkFormat format; VkDeviceSize offset,range; VkBufferView view; uint64_t id; };
    std::vector<View> views;
};

struct Image {
    uint64_t id = 0;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageType type = VK_IMAGE_TYPE_2D;
    VkImageAspectFlags aspects = 0;
    VkImageUsageFlags usage = 0;
    uint32_t width = 0,height = 0,depth = 1,levels = 1,layers = 1;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    // Where its contents stand, over the whole of it: the layout, the last writing that others have not been told of, and
    // who has been told since.
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 write_stages = 0;
    VkAccessFlags2 write_access = 0;
    VkPipelineStageFlags2 read_stages = 0;
    uint64_t used = 0,used_in_main = 0;
    bool targeted = false;        // the framebuffer that is drawn into holds it
    std::vector<uint32_t> drawn;  // the levels and layers drawn into since the barrier that made it a target
    uint64_t stored = 0;          // the renderer's memory barrier after which shaders last wrote to it
    struct View { VkImageViewType type; VkImageAspectFlags aspects; uint32_t level,levels,layer,layers; VkFormat format; VkImageView view; uint64_t id; };
    std::vector<View> views;
};

struct ViewRef { VkImageView view = VK_NULL_HANDLE; uint64_t id = 0; };

// Room for a frame's small contents, handed out in order and taken back whole when the frame is done.
struct RingPlace { Backing* backing = nullptr; VkDeviceSize offset = 0; uint8_t* at = nullptr; };

// ---- the device --------------------------------------------------------------------------------------------------------

struct Submission {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer uploads = VK_NULL_HANDLE,main = VK_NULL_HANDLE;
    uint64_t serial = 0;
    bool open = false,uploads_open = false,anything = false;
    std::vector<Backing*> rings;                  // staging and uniform room used by it
    std::vector<std::function<void()>> after;     // done once the card has finished it
};

struct Features {
    uint32_t mark = 0;                            // of all that the device was made with
    bool pipeline_libraries = false;   // a pipeline can be put together at once from parts made ahead
    bool provoking_vertex = false,depth_clip_control = false,wide_lines = false,line_modes = false,anisotropy = false;
    bool clocks = false,hdr_metadata = false,memory_budget = false,memory_priority = false,bresenham = false,sample_shading = false,shader_stencil = false,present_wait = false;
    bool subgroup_size = false,push_descriptor = false,texel_alignment = false,maintenance5 = false,feedback_layout = false;
    bool mapped_video_memory = false;             // the processor can write all of the card's memory
};

struct Device {
    HWND window = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties = {};
    VkPhysicalDeviceDriverProperties driver = {};
    VkPhysicalDeviceMemoryProperties memory = {};
    Features features;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t family = 0;
    uint32_t timestamp_bits = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VmaAllocator allocator = VK_NULL_HANDLE;
    VkSemaphore timeline = VK_NULL_HANDLE;
    uint64_t submitted = 0;                       // the last serial handed to the card
    uint64_t finished = 0;                        // the last serial known to be done
    bool lost = false;
    bool validating = false;
    std::vector<std::unique_ptr<Submission>> submissions;
    Submission* now = nullptr;                    // the one being recorded; its serial is submitted+1

    // The window's images.
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapchain_format = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR swapchain_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D swapchain_extent = {};
    std::vector<VkImage> swapchain_images;
    std::vector<VkSemaphore> present_ready;       // one for each image: signalled when it may be shown
    int swap_interval = 0;
    struct { bool on = false,pretend = false,told = false; float white = 0,peak = 0; } hdr;   // the window shows more than white; told: the screen knows how much
    uint32_t presented = 0;
};
extern Device dev;

bool CreateDevice(HWND window,std::string& why);
void DestroyDevice();

uint64_t NewId();
uint64_t CurrentSerial();
void HandOverEarly();                             // what is recorded, before a wait for something else
void FeedCard();
void Poll();                                      // learn how far the card has come
void WaitFor(uint64_t serial);
bool WaitFor(uint64_t serial,uint64_t nanoseconds);
void Submit();
VkCommandBuffer Main();                           // outside any pass: ends the one that is open
VkCommandBuffer MainInPass();
VkCommandBuffer Uploads();                        // runs before everything recorded in Main
void AfterCurrent(std::function<void()> work);

// The thread that calls the driver: see vk_record.cpp.
void StartRecording();
void StopRecording();
void LeaveThread(std::thread& thread);           // at an exit in the middle of things: waits a little, then goes without it
void LeaveRecording();
void LeaveWork();
bool EndWork(unsigned milliseconds);              // whether what the other threads had begun was over by then
void AnswerNothing();                             // from here on the renderer's calls do nothing
void InOrder(std::function<void()> work);         // done there, once all that was recorded before it has been
void SendRecording();                             // what was recorded so far need not wait for more
void FinishRecording();                           // waits until all of it is done
bool AwaitRecording(const std::function<bool()>& there,double milliseconds);
void NoteProgress();
extern PFN_vkCmdPipelineBarrier2 DirectBarrier; extern PFN_vkCmdBlitImage DirectBlit;   // for work given to InOrder

Backing* TakeBacking(VkDeviceSize size,bool mapped,bool readback = false);
void ReleaseBacking(Backing*& backing);
void TouchBacking(Backing* backing,bool main);
RingPlace RingRoom(VkDeviceSize size,VkDeviceSize alignment);
RingPlace StagingRoom(VkDeviceSize size);
VkBufferView TexelView(Backing* backing,VkFormat format,VkDeviceSize offset,VkDeviceSize range,uint64_t& id);

struct ImageDesc { VkImageType type; VkFormat format; uint32_t width,height,depth,levels,layers; VkSampleCountFlagBits samples; VkImageUsageFlags usage; };
Image* NewImage(const ImageDesc& desc);
void ReleaseImage(Image*& image);
ViewRef ViewOf(Image* image,VkImageViewType type,VkImageAspectFlags aspects,uint32_t level,uint32_t levels,uint32_t layer,uint32_t layers);

// Notes that an image is about to be used so, and puts the barrier it needs with the ones to be recorded next.
void Use(Image* image,VkImageLayout layout,VkPipelineStageFlags2 stages,VkAccessFlags2 access,bool discard = false);
bool ReadyFor(const Image* image,VkImageLayout layout,VkPipelineStageFlags2 stages);
void UseTarget(Image* image,VkImageLayout layout,VkPipelineStageFlags2 stages,VkAccessFlags2 access,int level,int layer);
void UseStorage(Image* image,VkPipelineStageFlags2 stages,bool written);
void UseBuffer(Backing* backing,VkPipelineStageFlags2 stages,bool written);
bool WritesUnsettled();
extern uint64_t ordered;                          // how many memory barriers the renderer has asked for
void FlushBarriers();                             // records the gathered barriers into Main
void MemoryBarrierNow(VkPipelineStageFlags2 from,VkAccessFlags2 from_access,VkPipelineStageFlags2 to,VkAccessFlags2 to_access);
bool BarriersWaiting();

// ---- formats -----------------------------------------------------------------------------------------------------------

struct FormatInfo {
    GLenum gl;
    VkFormat vk;
    VkImageAspectFlags aspects;
    uint8_t bytes;        // of one texel in Vulkan's own arrangement
    uint8_t channels;
    char kind;            // 'u' unorm8, 'h' half float, 'f' float, 'i' int32, 'U' uint32, 'd' depth, 's' depth with stencil
};
const FormatInfo* FormatOf(GLenum internal_format);
const FormatInfo* FormatOf(VkFormat format);
VkFormat TexelFormatOf(GLenum internal_format);
// Texels as the caller has them, to texels as the image has them, and back.
bool ConvertIn(const FormatInfo& to,GLenum format,GLenum type,const void* from,size_t from_row,void* into,uint32_t width,uint32_t rows);
bool ConvertOut(const FormatInfo& from,const void* texels,GLenum format,GLenum type,void* into,size_t into_row,uint32_t width,uint32_t rows);
size_t PixelBytes(GLenum format,GLenum type);

// ---- GL's objects ------------------------------------------------------------------------------------------------------

struct Buffer {
    GLuint name = 0;
    GLsizeiptr size = 0;
    GLenum usage = GL_STATIC_DRAW;
    Backing* backing = nullptr;
    std::vector<uint8_t> shadow;                  // the contents, for small buffers and those written in part
    bool shadowed = false;
    bool stale = false;                           // the shadow holds what the backing does not
    bool immutable = false;                       // persistently mapped: its backing may not be exchanged
    uint64_t version = 1;                         // of the shadow
    enum { AsVertices = 1,AsUniforms = 2,InSets = 4 }; int read_as = 0;   // what it has been read as: who must know when its contents move
    void* map = nullptr;
    GLintptr map_offset = 0; GLsizeiptr map_length = 0; bool map_temporary = false;
};

struct SamplerState {
    GLenum min_filter = GL_NEAREST_MIPMAP_LINEAR,mag_filter = GL_LINEAR;
    GLenum wrap_s = GL_REPEAT,wrap_t = GL_REPEAT,wrap_r = GL_REPEAT;
    GLenum compare_mode = GL_NONE,compare_func = GL_LEQUAL;
    float anisotropy = 1,lod_bias = 0,min_lod = -1000,max_lod = 1000;
    VkSampler made = VK_NULL_HANDLE; uint64_t made_id = 0;   // null when the state has changed since
};

struct Texture {
    GLuint name = 0;
    GLenum target = 0;
    const FormatInfo* format = nullptr;
    SamplerState sampler;
    int base_level = 0,max_level = 1000;
    struct Level { uint32_t width = 0,height = 0,depth = 0; std::vector<uint8_t> texels; bool given = false,waiting = false; };
    std::vector<Level> levels;                    // what has been said of each, and texels not yet handed on
    uint32_t samples = 1;
    Image* image = nullptr;
    VkImageUsageFlags wanted = 0;                 // attachment and storage use asked of it so far
    bool full_chain = false;                      // generated levels were asked for
    // A buffer's contents seen as a texture.
    Buffer* buffer = nullptr; VkFormat buffer_format = VK_FORMAT_UNDEFINED;
    uint64_t version = 1;                         // changes with whatever a descriptor of it is made from
    // The view that shaders read it by, found once for each version.
    uint64_t seen_version = 0; ViewRef seen; bool seen_depth = false,seen_whole = false;
};

struct Renderbuffer { GLuint name = 0; const FormatInfo* format = nullptr; uint32_t width = 0,height = 0,samples = 1; Image* image = nullptr; };

struct Attachment { Texture* texture = nullptr; Renderbuffer* renderbuffer = nullptr; int level = 0,layer = 0; bool layered = false; };

struct Framebuffer {
    GLuint name = 0;
    bool ever_bound = false;
    Attachment colors[MaxColors],depth,stencil;
    GLenum draw_buffers[MaxColors] = {GL_COLOR_ATTACHMENT0};
    GLenum read_buffer = GL_COLOR_ATTACHMENT0;
};

struct Attribute { bool enabled = false; GLint size = 4; GLenum type = GL_FLOAT; bool normalized = false,integer = false; GLsizei stride = 0; GLsizeiptr offset = 0; Buffer* buffer = nullptr; };
struct VertexArray { GLuint name = 0; Attribute attributes[MaxAttributes]; Buffer* elements = nullptr; uint64_t version = 1; };

struct Query {
    GLuint name = 0; GLenum target = 0;
    struct Part { VkQueryPool pool; uint32_t slot; uint64_t serial; };
    std::vector<Part> parts;                      // two moments, or one, or a count for each pass it reached over
    bool active = false,read = false; uint64_t result = 0;
};

struct Sync { uint64_t serial; };

template<typename T> struct Names {
    std::vector<std::unique_ptr<T>> held;         // by name; name 0 is nothing
    std::vector<GLuint> free;
    GLuint add() {
        if (held.empty()) held.emplace_back();
        GLuint name;
        if (!free.empty()) { name = free.back(); free.pop_back(); } else { name = GLuint(held.size()); held.emplace_back(); }
        held[name].reset(new T); held[name]->name = name;
        return name;
    }
    T* get(GLuint name) { return name < held.size() ? held[name].get() : nullptr; }
    void drop(GLuint name) { if (name && name < held.size() && held[name]) { held[name].reset(); free.push_back(name); } }
};

// ---- programs ----------------------------------------------------------------------------------------------------------

enum class Kind : uint8_t { Sampler,Texel,Image,Storage,Uniform };

struct Resource {                                 // one binding of a program
    std::string name;
    Kind kind = Kind::Sampler;
    uint32_t set = 0,binding = 0;
    VkShaderStageFlags stages = 0; VkPipelineStageFlags2 waits = 0;
    GLenum target = 0;                            // which of a unit's textures it reads
    VkImageViewType view = VK_IMAGE_VIEW_TYPE_2D;
    bool shadow = false,integer = false,written = false;
    int unit = 0;                                 // texture unit, image unit, uniform or storage binding point
    uint32_t bytes = 0;                           // of a uniform block
    int loose = -1;                               // the stage whose loose uniforms it holds, or -1
};

// ---- other threads -----------------------------------------------------------------------------------------------------

// Work for other threads, the most urgent first. Whoever comes to need it before any of them has begun does it itself.
struct Work { std::function<void()> run; std::atomic<bool> taken{false}; };
enum Urgency { Soon,Next,Ahead,Whenever,Urgencies };   // the first two: what a draw may come to wait for
void InBackground(std::shared_ptr<Work> work,Urgency urgency);
void FinishPressing();                            // waits for all of the first two kinds

template<typename T> struct Later {
    std::shared_future<T> value; std::shared_ptr<Work> work;
    bool valid() const { return value.valid(); }
    bool ready() const { return value.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }
    T get() const { if (work && !work->taken.exchange(true)) { work->run(); work->run = nullptr; } return value.get(); }
    bool drop() const { return work && !work->taken.exchange(true); }     // true: it had not been begun, and now never will be
    static Later of(const T& there) { std::promise<T> promise; promise.set_value(there); Later later; later.value = promise.get_future().share(); return later; }
    static Later start(Urgency urgency,std::function<T()> make) {
        Later later; auto promise = std::make_shared<std::promise<T>>(); later.value = promise->get_future().share();
        later.work = std::make_shared<Work>(); later.work->run = [promise,make] { promise->set_value(make()); };
        InBackground(later.work,urgency); return later;
    }
};

struct LooseUniform {
    std::string name;
    char base = 'f';                              // f, i, u or b
    uint8_t rows = 1,columns = 1;
    int count = 1;
    int resource = -1;                            // for a sampler or an image: which
    struct Place { bool used = false; uint32_t offset = 0,array_stride = 0,matrix_stride = 0; } places[2]; // vertex or compute, fragment
    GLint location = 0;
    int switch_at = -1;                           // among the switches that a variant of the program may settle
};

struct Shader { GLuint name = 0; GLenum type = 0; std::string source; bool compiled = false; bool ok = false; std::string log; bool doomed = false; int uses = 0; };

// Descriptors stand in three sets, by how often they change: uniform blocks, whose places each draw may give anew; buffers and
// images that are written, whose memory changes with the frame; and textures, which change with what is drawn.
enum { SetUniforms,SetBuffers,SetTextures,SetCount };
struct Layouts { VkDescriptorSetLayout sets[SetCount] = {}; VkPipelineLayout pipeline = VK_NULL_HANDLE; uint64_t id = 0; };

// The fragment shader made again with some of the renderer's switches settled: what they leave out is not there to be read, nor
// to have registers kept for it. The program as it was written draws until this is ready.
struct Variant { uint32_t fixed = 0; std::once_flag once; VkShaderModule module = VK_NULL_HANDLE; uint64_t live = ~0ull; };  // live: the resources that are still read

struct Program {
    GLuint name = 0;
    std::vector<Shader*> shaders;
    struct Stage { std::vector<uint32_t> code; uint64_t hash = 0; VkShaderModule module = VK_NULL_HANDLE; };
    Stage stages[2];                              // vertex or compute, fragment
    std::string vertex_source;                    // for the drawing of points, which needs a size said
    std::string fragment_source;                  // for variants, if it has switches
    std::map<std::string,uint32_t> varyings; std::set<std::string> ungiven;      // places of what goes from stage to stage
    std::map<uint32_t,std::shared_ptr<Variant>> variants;
    uint32_t fixed = 0; bool fixed_stale = true;  // how the switches stand, two bits each: 0 as the uniform says, else its value and one
    VkShaderModule points = VK_NULL_HANDLE;
    bool compute = false,linked = false,doomed = false,clips = false,ahead = false;
    std::string log;
    std::shared_ptr<void> pending;                // the work of another thread, until it is asked after
    std::vector<Resource> resources;
    std::vector<uint32_t> members[SetCount];      // resources by the set they are in, in order of binding
    // What each draw asks of them, close together; laid out again (LaySlots) whenever one is given another unit.
    struct Slot { int unit,loose; uint32_t bytes; GLenum target; VkPipelineStageFlags2 waits; bool simple; }; std::vector<Slot> slots[SetCount];
    // The descriptor sets it was last drawn with, and how things stood when they were found.
    struct Found { VkDescriptorSet set = VK_NULL_HANDLE; std::vector<uint64_t> key; uint64_t hash = 0,moment = 0,layouts = 0,serial = 0,live = 0; } found[SetCount];
    std::vector<LooseUniform> uniforms;
    std::unordered_map<std::string,GLint> locations;
    std::vector<std::pair<int,int>> by_location;  // uniform and element
    std::vector<uint8_t> loose[2]; bool loose_dirty[2] = {true,true};
    uint64_t loose_serial[2] = {}; Backing* loose_backing[2] = {}; VkDeviceSize loose_offset[2] = {};
    uint32_t inputs = 0;                          // vertex attributes it reads
    char input_base[MaxAttributes] = {};
    uint32_t outputs = 0;                         // colours it writes
    uint64_t units[SetCount] = {};                // texture units it reads by way of each set
    bool stores = false;                          // writes images or storage buffers
    Layouts layouts;
    uint64_t hash = 0;                            // of its code: what pipelines kept on disk know it by
    std::unordered_map<uint64_t,Later<VkPipeline>> pipelines; // by a hash of their state; made by other threads or here
    // Parts holding the shaders, made ahead, and what was put together from them to draw with while the whole is being made.
    std::unordered_map<uint64_t,Later<VkPipeline>> pieces; std::unordered_map<uint64_t,VkPipeline> stopgaps;
};

void ShaderSource(Shader& shader);                // checks and keeps
void LinkProgram(Program& program);               // starts it; FinishLink waits and lays the bindings out
void FinishLink(Program& program);
bool LinkIsDone(Program& program);                // asks, and does not wait: it is linked, and could be drawn with at once
bool PartsAreReady(const Program& program);
void LaySlots(Program& program);
void DestroyProgram(Program& program);
uint32_t SwitchesOf(Program& program);
std::shared_ptr<Variant> VariantFor(Program& program,uint32_t fixed);
void MakeVariant(const Program& program,Variant& variant);
void OpenCaches();
void SaveCaches();
void CloseCaches();

// ---- state -------------------------------------------------------------------------------------------------------------

struct BlendState { bool enabled = false; GLenum source = GL_ONE,target = GL_ZERO,source_alpha = GL_ONE,target_alpha = GL_ZERO,equation = GL_FUNC_ADD,equation_alpha = GL_FUNC_ADD; };

struct Range { Buffer* buffer = nullptr; GLintptr offset = 0; GLsizeiptr size = 0; // 0: all of it
    uint64_t pushed_version = 0,pushed_serial = 0; VkDeviceSize pushed_offset = 0; Backing* pushed = nullptr; bool in_sets = false; };

struct Unit { Texture* tex_2d = nullptr,*tex_array = nullptr,*tex_3d = nullptr,*tex_ms = nullptr,*tex_buffer = nullptr; struct SamplerObject* sampler = nullptr; };
struct SamplerObject { GLuint name = 0; SamplerState state; };
struct ImageUnit { Texture* texture = nullptr; int level = 0; bool layered = false; int layer = 0; };

struct State {
    // Names bound.
    int active = 0;
    Unit units[MaxUnits];
    ImageUnit images[MaxImageUnits];
    Range uniforms[MaxUniformBindings],storage[MaxStorageBindings];
    Buffer* array = nullptr,*copy_write = nullptr,*uniform = nullptr,*shader_storage = nullptr,*texel = nullptr,*pack = nullptr;
    VertexArray* vertex_array = nullptr;
    Framebuffer* draw = nullptr,*read = nullptr;
    Renderbuffer* renderbuffer = nullptr;
    Program* program = nullptr;
    // Fixed function.
    BlendState blends[MaxColors];
    GLboolean masks[MaxColors][4];
    float blend_color[4] = {};
    bool cull = false; GLenum cull_face = GL_BACK,front = GL_CCW;
    bool depth_test = false; GLenum depth_func = GL_LESS; GLboolean depth_mask = GL_TRUE;
    bool stencil_test = false; GLenum stencil_func = GL_ALWAYS; GLint stencil_ref = 0; GLuint stencil_read = ~0u,stencil_write = ~0u;
    GLenum stencil_fail = GL_KEEP,stencil_depth_fail = GL_KEEP,stencil_pass = GL_KEEP;
    bool scissor_test = false; GLint scissor[4] = {}; GLint viewport[4] = {};
    bool polygon_offset = false; float offset_factor = 0,offset_units = 0;
    bool multisample = true,sample_shading = false; float min_sample_shading = 0;
    bool clip_distance = false; bool dither = true;
    GLenum polygon_mode = GL_FILL; float line_width = 1,point_size = 1;
    float clear_color[4] = {}; double clear_depth = 1; GLint clear_stencil = 0;
    GLint unpack_alignment = 4,unpack_row = 0,unpack_skip_rows = 0,unpack_skip_pixels = 0;
    GLint pack_alignment = 4,pack_row = 0,pack_skip_rows = 0,pack_skip_pixels = 0;
};
extern State gl;

extern Names<Buffer> buffers;
extern Names<Texture> textures;
extern Names<Renderbuffer> renderbuffers;
extern Names<Framebuffer> framebuffers;
extern Names<VertexArray> vertex_arrays;
extern Names<SamplerObject> samplers;
extern Names<Query> queries;
extern Names<Program> programs;
extern Names<Shader> shaders;

// What a draw must look at again. Set by the calls, cleared by the draw.
enum Dirty : uint32_t { DirtyTarget = 1,DirtyPipeline = 2,DirtyVertex = 4,DirtyUniforms = 8,DirtyViewport = 32,DirtyScissor = 64,
    DirtyDepth = 128,DirtyRaster = 256,DirtyBlendColor = 512,DirtyAll = 0xffffffffu };
extern uint32_t dirty;

// When each thing that a descriptor set is made from last changed, on one count that goes up with every change.
struct Moments { uint64_t now = 1,textures = 1,buffers = 1,layouts = 1,units[MaxUnits] = {}; };
extern Moments moments;
inline void UnitMoved(int unit) { moments.units[unit] = ++moments.now; }
inline void TexturesMoved() { moments.textures = ++moments.now; }
inline void BuffersMoved() { moments.buffers = ++moments.now; }
inline void LayoutsMoved() { ++moments.layouts; }

// ---- between the files -------------------------------------------------------------------------------------------------

Backing* BackingOf(Buffer& buffer);               // with the shadow's contents in it
Image* ImageOf(Texture& texture,VkImageUsageFlags usage); // made, or made anew, to serve that use
Image* ImageOf(Renderbuffer& renderbuffer);
Image* ImageOf(const Attachment& attachment,VkImageUsageFlags usage);
VkSampler SamplerOf(SamplerState& state,uint64_t& id);
void EndPass();
bool InPass();
void ForgetPass();                                // a submission has ended: nothing is bound any more
void FlushClears();                               // clears that no drawing has followed
void BeginQueriesInPass(); void EndQueriesInPass();
void ForgetSets(uint64_t id);
void ImageGoing(const Image* image);               // it is about to be let go: no pass or waiting clear may name it
Framebuffer* WindowBuffer();                      // what name 0 stands for
void FitWindowBuffer();
void ReadImage(Image* image,VkImageAspectFlags aspect,uint32_t level,uint32_t layer,uint32_t layers,VkOffset3D at,VkExtent3D size,std::vector<uint8_t>& into);
void InitDraw(); void CloseDraw(); void InitObjects(); void CloseObjects(); void ClosePrograms();
void SweepPrograms();                            // ends those deleted whose pipelines are no longer being made
void PreparePipelines(Program& program); void ForgetPipelines(Program& program); void ForgetPieces();
void TidySets();
// With -vulkan-passes <frame>: what each pass, copy and gathering of barriers of that frame took on the card, in the log.
bool Stamping(); void Stamp(const char* format,...); void StampPass(bool begins);
VkCompareOp CompareOf(GLenum func);
void CompileText(GLenum type,const std::string& source,bool points,std::vector<uint32_t>& code,std::string& log);
// What is kept on disk of the pipelines a program was drawn with, so that the next run can make them before they are needed.
void RememberPipeline(uint64_t program_hash,const void* key,size_t bytes);
std::vector<std::vector<uint8_t>> RememberedPipelines(uint64_t program_hash);
VkPipelineCache DriverCache();
VkShaderModule PointsModule(Program& program);

// Counts, for the log and the tests.
struct Counts { uint64_t draws,passes,barriers,sets,pipelines,submissions,uploads,upload_bytes,main_uploads,ring_bytes; double pipeline_ms,wait_ms; };
extern Counts counts;

}
