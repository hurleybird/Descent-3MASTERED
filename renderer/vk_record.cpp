/*
* Descent 3MASTERED
*
* The Vulkan device: the thread that writes command buffers, hands them to the card and shows the window's images.
*
* The driver takes some time over each command it is given, and the renderer gives thousands a frame. The device's own code
* calls vkCmd... as ever; between it and the driver the calls are noted down in blocks of memory, and this other thread makes
* them, in the same order, while the frame is still being thought out. With -vulkan-one-thread they are made at once.
* See vk_local.h.
*/
#include "vk_local.h"
#include "args.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <type_traits>

namespace vkd {

struct Block { std::vector<uint64_t> words; size_t used = 0; uint64_t number = 0; uint8_t* at() { return reinterpret_cast<uint8_t*>(words.data()); } };
constexpr size_t BlockBytes = 48*1024,Step = 16;

static std::thread recorder; static bool threaded = false;
static std::mutex lock; static std::condition_variable there; static std::deque<std::unique_ptr<Block>> given,empty; static bool over = false;
static std::unique_ptr<Block> filling; static uint64_t sent = 0;
static std::atomic<uint64_t> done{0}; static std::atomic<bool> awaited{false}; static HANDLE progress = nullptr;

struct Head { void (*run)(Head*); size_t bytes; };
template<class F> struct Node : Head { F work; explicit Node(const F& f) : work(f) {} };
constexpr size_t Round(size_t bytes) { return (bytes+Step-1)/Step*Step; }

static void RunBlock(Block& block) {
    for (size_t at = 0; at < block.used;) { Head* const head = reinterpret_cast<Head*>(block.at()+at); const size_t bytes = head->bytes; head->run(head); at += bytes; }
    block.used = 0;
}
static void Send() {
    if (!filling || !filling->used) return;
    filling->number = ++sent;
    { std::lock_guard<std::mutex> hold(lock); given.push_back(std::move(filling)); }
    there.notify_one();
}
static uint8_t* Room(size_t bytes) {
    if (filling && filling->used+bytes > filling->words.size()*8) Send();
    if (!filling) {
        { std::lock_guard<std::mutex> hold(lock); if (!empty.empty()) { filling = std::move(empty.front()); empty.pop_front(); } }
        if (!filling) filling.reset(new Block);
        const size_t words = (std::max(bytes,BlockBytes)+7)/8; if (filling->words.size() < words) filling->words.resize(words);
        filling->used = 0;
    }
    uint8_t* const at = filling->at()+filling->used; filling->used += bytes;
    return at;
}
// Notes work down, with room after it for the lists it points to; tells where that room is.
template<class F> static F* Put(const F& work,size_t lists = 0,uint8_t** room = nullptr) {
    static_assert(std::is_trivially_destructible<F>::value,"what is noted down is thrown away without a word");
    const size_t own = Round(sizeof(Node<F>)),bytes = own+Round(lists);
    uint8_t* const at = Room(bytes); Node<F>* const node = new (at) Node<F>(work);
    node->run = [](Head* head) { static_cast<Node<F>*>(head)->work(); }; node->bytes = bytes;
    if (room) *room = at+own;
    return &node->work;
}
template<class T> static size_t Bytes(const T*,size_t count) { return (count*sizeof(T)+7)/8*8; }
template<class T> static const T* Copy(uint8_t*& room,const T* from,size_t count) {
    if (!from || !count) return nullptr;
    std::memcpy(room,from,count*sizeof(T)); const T* const at = reinterpret_cast<const T*>(room); room += Bytes(from,count); return at;
}

// ---- the calls ---------------------------------------------------------------------------------------------------------

template<class T> struct Plain;
template<class... A> struct Plain<void (VKAPI_PTR*)(A...)> {
    typedef void (VKAPI_PTR* Function)(A...);
    template<Function* Real> static void VKAPI_CALL Call(A... a) { Put([=] { (*Real)(a...); }); }
};
#define PLAIN(X) X(vkCmdBindIndexBuffer) X(vkCmdBindPipeline) X(vkCmdDispatch) X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkCmdEndRendering) X(vkCmdFillBuffer) \
    X(vkCmdSetCullMode) X(vkCmdSetDepthBias) X(vkCmdSetDepthBiasEnable) X(vkCmdSetDepthCompareOp) X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable) X(vkCmdSetFrontFace) X(vkCmdSetLineWidth) \
    X(vkCmdSetPrimitiveTopology) X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilOp) X(vkCmdSetStencilReference) X(vkCmdSetStencilTestEnable) X(vkCmdSetStencilWriteMask) X(vkCmdWriteTimestamp2)
#define LISTED(X) X(vkCmdBeginRendering) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdBlitImage) X(vkCmdClearAttachments) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdCopyBuffer) \
    X(vkCmdCopyBufferToImage) X(vkCmdCopyImage) X(vkCmdCopyImageToBuffer) X(vkCmdPipelineBarrier2) X(vkCmdResolveImage) X(vkCmdSetBlendConstants) X(vkCmdSetScissor) X(vkCmdSetViewport)
PFN_vkCmdPipelineBarrier2 DirectBarrier = nullptr; PFN_vkCmdBlitImage DirectBlit = nullptr;
#define REAL(name) static PFN_##name real_##name;
PLAIN(REAL) LISTED(REAL)
#undef REAL

static void VKAPI_CALL noted_vkCmdBeginRendering(VkCommandBuffer commands,const VkRenderingInfo* from) {
    struct Work { VkCommandBuffer commands; VkRenderingInfo info; void operator()() { real_vkCmdBeginRendering(commands,&info); } } work = {commands,*from};
    uint8_t* room; const size_t depth = from->pDepthAttachment ? 1 : 0,stencil = from->pStencilAttachment ? 1 : 0;
    Work* const at = Put(work,(from->colorAttachmentCount+depth+stencil)*Bytes(from->pColorAttachments,1),&room);
    at->info.pColorAttachments = Copy(room,from->pColorAttachments,from->colorAttachmentCount); at->info.pDepthAttachment = Copy(room,from->pDepthAttachment,depth); at->info.pStencilAttachment = Copy(room,from->pStencilAttachment,stencil);
}
static void VKAPI_CALL noted_vkCmdBindDescriptorSets(VkCommandBuffer commands,VkPipelineBindPoint point,VkPipelineLayout layout,uint32_t first,uint32_t count,const VkDescriptorSet* sets,uint32_t offsets_count,const uint32_t* offsets) {
    struct Work { VkCommandBuffer commands; VkPipelineBindPoint point; VkPipelineLayout layout; uint32_t first,count,offsets_count; const VkDescriptorSet* sets; const uint32_t* offsets;
        void operator()() { real_vkCmdBindDescriptorSets(commands,point,layout,first,count,sets,offsets_count,offsets); } } work = {commands,point,layout,first,count,offsets_count,nullptr,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(sets,count)+Bytes(offsets,offsets_count),&room); at->sets = Copy(room,sets,count); at->offsets = Copy(room,offsets,offsets_count);
}
static void VKAPI_CALL noted_vkCmdBindVertexBuffers(VkCommandBuffer commands,uint32_t first,uint32_t count,const VkBuffer* buffers,const VkDeviceSize* offsets) {
    struct Work { VkCommandBuffer commands; uint32_t first,count; const VkBuffer* buffers; const VkDeviceSize* offsets; void operator()() { real_vkCmdBindVertexBuffers(commands,first,count,buffers,offsets); } } work = {commands,first,count,nullptr,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(buffers,count)+Bytes(offsets,count),&room); at->buffers = Copy(room,buffers,count); at->offsets = Copy(room,offsets,count);
}
static void VKAPI_CALL noted_vkCmdBlitImage(VkCommandBuffer commands,VkImage from,VkImageLayout from_layout,VkImage to,VkImageLayout to_layout,uint32_t count,const VkImageBlit* regions,VkFilter filter) {
    struct Work { VkCommandBuffer commands; VkImage from,to; VkImageLayout from_layout,to_layout; uint32_t count; const VkImageBlit* regions; VkFilter filter; void operator()() { real_vkCmdBlitImage(commands,from,from_layout,to,to_layout,count,regions,filter); } } work = {commands,from,to,from_layout,to_layout,count,nullptr,filter};
    uint8_t* room; Work* const at = Put(work,Bytes(regions,count),&room); at->regions = Copy(room,regions,count);
}
static void VKAPI_CALL noted_vkCmdClearAttachments(VkCommandBuffer commands,uint32_t count,const VkClearAttachment* attachments,uint32_t rect_count,const VkClearRect* rects) {
    struct Work { VkCommandBuffer commands; uint32_t count,rect_count; const VkClearAttachment* attachments; const VkClearRect* rects; void operator()() { real_vkCmdClearAttachments(commands,count,attachments,rect_count,rects); } } work = {commands,count,rect_count,nullptr,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(attachments,count)+Bytes(rects,rect_count),&room); at->attachments = Copy(room,attachments,count); at->rects = Copy(room,rects,rect_count);
}
static void VKAPI_CALL noted_vkCmdClearColorImage(VkCommandBuffer commands,VkImage image,VkImageLayout layout,const VkClearColorValue* value,uint32_t count,const VkImageSubresourceRange* ranges) {
    struct Work { VkCommandBuffer commands; VkImage image; VkImageLayout layout; VkClearColorValue value; uint32_t count; const VkImageSubresourceRange* ranges; void operator()() { real_vkCmdClearColorImage(commands,image,layout,&value,count,ranges); } } work = {commands,image,layout,*value,count,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(ranges,count),&room); at->ranges = Copy(room,ranges,count);
}
static void VKAPI_CALL noted_vkCmdClearDepthStencilImage(VkCommandBuffer commands,VkImage image,VkImageLayout layout,const VkClearDepthStencilValue* value,uint32_t count,const VkImageSubresourceRange* ranges) {
    struct Work { VkCommandBuffer commands; VkImage image; VkImageLayout layout; VkClearDepthStencilValue value; uint32_t count; const VkImageSubresourceRange* ranges; void operator()() { real_vkCmdClearDepthStencilImage(commands,image,layout,&value,count,ranges); } } work = {commands,image,layout,*value,count,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(ranges,count),&room); at->ranges = Copy(room,ranges,count);
}
static void VKAPI_CALL noted_vkCmdCopyBuffer(VkCommandBuffer commands,VkBuffer from,VkBuffer to,uint32_t count,const VkBufferCopy* regions) {
    struct Work { VkCommandBuffer commands; VkBuffer from,to; uint32_t count; const VkBufferCopy* regions; void operator()() { real_vkCmdCopyBuffer(commands,from,to,count,regions); } } work = {commands,from,to,count,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(regions,count),&room); at->regions = Copy(room,regions,count);
}
static void VKAPI_CALL noted_vkCmdCopyBufferToImage(VkCommandBuffer commands,VkBuffer from,VkImage to,VkImageLayout layout,uint32_t count,const VkBufferImageCopy* regions) {
    struct Work { VkCommandBuffer commands; VkBuffer from; VkImage to; VkImageLayout layout; uint32_t count; const VkBufferImageCopy* regions; void operator()() { real_vkCmdCopyBufferToImage(commands,from,to,layout,count,regions); } } work = {commands,from,to,layout,count,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(regions,count),&room); at->regions = Copy(room,regions,count);
}
static void VKAPI_CALL noted_vkCmdCopyImageToBuffer(VkCommandBuffer commands,VkImage from,VkImageLayout layout,VkBuffer to,uint32_t count,const VkBufferImageCopy* regions) {
    struct Work { VkCommandBuffer commands; VkImage from; VkBuffer to; VkImageLayout layout; uint32_t count; const VkBufferImageCopy* regions; void operator()() { real_vkCmdCopyImageToBuffer(commands,from,layout,to,count,regions); } } work = {commands,from,to,layout,count,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(regions,count),&room); at->regions = Copy(room,regions,count);
}
static void VKAPI_CALL noted_vkCmdCopyImage(VkCommandBuffer commands,VkImage from,VkImageLayout from_layout,VkImage to,VkImageLayout to_layout,uint32_t count,const VkImageCopy* regions) {
    struct Work { VkCommandBuffer commands; VkImage from,to; VkImageLayout from_layout,to_layout; uint32_t count; const VkImageCopy* regions; void operator()() { real_vkCmdCopyImage(commands,from,from_layout,to,to_layout,count,regions); } } work = {commands,from,to,from_layout,to_layout,count,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(regions,count),&room); at->regions = Copy(room,regions,count);
}
static void VKAPI_CALL noted_vkCmdResolveImage(VkCommandBuffer commands,VkImage from,VkImageLayout from_layout,VkImage to,VkImageLayout to_layout,uint32_t count,const VkImageResolve* regions) {
    struct Work { VkCommandBuffer commands; VkImage from,to; VkImageLayout from_layout,to_layout; uint32_t count; const VkImageResolve* regions; void operator()() { real_vkCmdResolveImage(commands,from,from_layout,to,to_layout,count,regions); } } work = {commands,from,to,from_layout,to_layout,count,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(regions,count),&room); at->regions = Copy(room,regions,count);
}
static void VKAPI_CALL noted_vkCmdPipelineBarrier2(VkCommandBuffer commands,const VkDependencyInfo* from) {
    struct Work { VkCommandBuffer commands; VkDependencyInfo info; void operator()() { real_vkCmdPipelineBarrier2(commands,&info); } } work = {commands,*from};
    uint8_t* room; Work* const at = Put(work,Bytes(from->pMemoryBarriers,from->memoryBarrierCount)+Bytes(from->pBufferMemoryBarriers,from->bufferMemoryBarrierCount)+Bytes(from->pImageMemoryBarriers,from->imageMemoryBarrierCount),&room);
    at->info.pMemoryBarriers = Copy(room,from->pMemoryBarriers,from->memoryBarrierCount); at->info.pBufferMemoryBarriers = Copy(room,from->pBufferMemoryBarriers,from->bufferMemoryBarrierCount);
    at->info.pImageMemoryBarriers = Copy(room,from->pImageMemoryBarriers,from->imageMemoryBarrierCount);
}
static void VKAPI_CALL noted_vkCmdSetBlendConstants(VkCommandBuffer commands,const float constants[4]) {
    struct Work { VkCommandBuffer commands; float constants[4]; void operator()() { real_vkCmdSetBlendConstants(commands,constants); } } work = {commands,{constants[0],constants[1],constants[2],constants[3]}}; Put(work);
}
static void VKAPI_CALL noted_vkCmdSetScissor(VkCommandBuffer commands,uint32_t first,uint32_t count,const VkRect2D* areas) {
    struct Work { VkCommandBuffer commands; uint32_t first,count; const VkRect2D* areas; void operator()() { real_vkCmdSetScissor(commands,first,count,areas); } } work = {commands,first,count,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(areas,count),&room); at->areas = Copy(room,areas,count);
}
static void VKAPI_CALL noted_vkCmdSetViewport(VkCommandBuffer commands,uint32_t first,uint32_t count,const VkViewport* views) {
    struct Work { VkCommandBuffer commands; uint32_t first,count; const VkViewport* views; void operator()() { real_vkCmdSetViewport(commands,first,count,views); } } work = {commands,first,count,nullptr};
    uint8_t* room; Work* const at = Put(work,Bytes(views,count),&room); at->views = Copy(room,views,count);
}

// ---- the thread --------------------------------------------------------------------------------------------------------

static void Record() {
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
    for (;;) {
        std::unique_ptr<Block> block;
        {
            std::unique_lock<std::mutex> hold(lock);
            there.wait(hold,[] { return over || !given.empty(); });
            if (given.empty()) return;
            block = std::move(given.front()); given.pop_front();
        }
        const uint64_t number = block->number; RunBlock(*block);
        { std::lock_guard<std::mutex> hold(lock); if (empty.size() < 64) empty.push_back(std::move(block)); }
        done.store(number); NoteProgress();
    }
}

void NoteProgress() { if (awaited.load()) SetEvent(progress); }

void StartRecording() {
    if (!threaded) { DirectBarrier = vkCmdPipelineBarrier2; DirectBlit = vkCmdBlitImage; }
    if (threaded || FindArg("-vulkan-one-thread")) return;
#define TAKE(name) real_##name = name; name = &Plain<PFN_##name>::Call<&real_##name>;
    PLAIN(TAKE)
#undef TAKE
#define TAKE(name) real_##name = name; name = noted_##name;
    LISTED(TAKE)
#undef TAKE
    if (!progress) progress = CreateEventA(nullptr,FALSE,FALSE,nullptr);
    over = false; sent = 0; done = 0; threaded = true; recorder = std::thread(Record);
}
void StopRecording() {
    if (!threaded) return;
    Send(); { std::lock_guard<std::mutex> hold(lock); over = true; }
    there.notify_one(); recorder.join(); threaded = false; given.clear(); empty.clear(); filling.reset();
#define GIVE(name) name = real_##name;
    PLAIN(GIVE) LISTED(GIVE)
#undef GIVE
}

void LeaveThread(std::thread& thread) {
    if (!thread.joinable()) return;
    if (thread.get_id() != std::this_thread::get_id() && WaitForSingleObject(thread.native_handle(),3000) == WAIT_OBJECT_0) thread.join(); else thread.detach();
}
void LeaveRecording() {
    if (!threaded) return;
    { std::lock_guard<std::mutex> hold(lock); over = true; given.clear(); }
    there.notify_one(); LeaveThread(recorder); threaded = false;
}

void InOrder(std::function<void()> work) {
    if (!threaded) { work(); return; }
    auto* const held = new std::function<void()>(std::move(work)); Put([held] { (*held)(); delete held; });
}
void SendRecording() { if (threaded) Send(); }

bool AwaitRecording(const std::function<bool()>& there_yet,double milliseconds) {
    if (there_yet()) return true;
    if (!threaded) return false;
    // The driver may ask something of the window while it shows an image, and the window is this thread's: it is answered meanwhile.
    const ULONGLONG from = GetTickCount64(); awaited = true; bool arrived;
    while (!(arrived = there_yet())) {
        const double left = milliseconds-double(GetTickCount64()-from); if (left <= 0) break;
        MsgWaitForMultipleObjects(1,&progress,FALSE,DWORD(std::min(left,50.)),QS_SENDMESSAGE);
        MSG message; PeekMessage(&message,nullptr,0,0,PM_NOREMOVE|PM_QS_SENDMESSAGE);
    }
    awaited = false;
    return arrived;
}
void FinishRecording() {
    if (!threaded) return;
    Send(); const uint64_t wanted = sent; AwaitRecording([wanted] { return done.load() >= wanted; },1.e12);
}

}
