/*
* Descent 3MASTERED
*
* The Vulkan device: buffers, textures, framebuffers, queries and fences, as the renderer names them. See vk_local.h.
*/
#include "vk_local.h"
#include <algorithm>
#include <cmath>

namespace vkd {

Names<Buffer> buffers;
Names<Texture> textures;
Names<Renderbuffer> renderbuffers;
Names<Framebuffer> framebuffers;
Names<VertexArray> vertex_arrays;
Names<SamplerObject> samplers;
Names<Query> queries;

constexpr VkPipelineStageFlags2 ReadingStages = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;

// ---- formats -----------------------------------------------------------------------------------------------------------

static const FormatInfo formats[] = {
    {GL_RGBA8,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT,4,4,'u'},
    {GL_RGBA,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT,4,4,'u'},
    {GL_RGB,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT,4,4,'u'},
    {GL_RGB8,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT,4,4,'u'},
    {GL_RGB5_A1,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT,4,4,'u'},
    {GL_RGBA4,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT,4,4,'u'},
    {GL_RGB10_A2,VK_FORMAT_A2B10G10R10_UNORM_PACK32,VK_IMAGE_ASPECT_COLOR_BIT,4,4,'p'},
    {GL_RG8,VK_FORMAT_R8G8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT,2,2,'u'},
    {GL_R8,VK_FORMAT_R8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT,1,1,'u'},
    {GL_RGBA16F,VK_FORMAT_R16G16B16A16_SFLOAT,VK_IMAGE_ASPECT_COLOR_BIT,8,4,'h'},
    {GL_RG16F,VK_FORMAT_R16G16_SFLOAT,VK_IMAGE_ASPECT_COLOR_BIT,4,2,'h'},
    {GL_R16F,VK_FORMAT_R16_SFLOAT,VK_IMAGE_ASPECT_COLOR_BIT,2,1,'h'},
    {GL_RGBA32F,VK_FORMAT_R32G32B32A32_SFLOAT,VK_IMAGE_ASPECT_COLOR_BIT,16,4,'f'},
    {GL_RG32F,VK_FORMAT_R32G32_SFLOAT,VK_IMAGE_ASPECT_COLOR_BIT,8,2,'f'},
    {GL_R32F,VK_FORMAT_R32_SFLOAT,VK_IMAGE_ASPECT_COLOR_BIT,4,1,'f'},
    {GL_R32UI,VK_FORMAT_R32_UINT,VK_IMAGE_ASPECT_COLOR_BIT,4,1,'U'},
    {GL_RG32UI,VK_FORMAT_R32G32_UINT,VK_IMAGE_ASPECT_COLOR_BIT,8,2,'U'},
    {GL_R32I,VK_FORMAT_R32_SINT,VK_IMAGE_ASPECT_COLOR_BIT,4,1,'i'},
    {GL_RGBA32UI,VK_FORMAT_R32G32B32A32_UINT,VK_IMAGE_ASPECT_COLOR_BIT,16,4,'U'},
    {GL_DEPTH_COMPONENT32F,VK_FORMAT_D32_SFLOAT,VK_IMAGE_ASPECT_DEPTH_BIT,4,1,'d'},
    {GL_DEPTH_COMPONENT24,VK_FORMAT_D32_SFLOAT,VK_IMAGE_ASPECT_DEPTH_BIT,4,1,'d'},
    {GL_DEPTH_COMPONENT,VK_FORMAT_D32_SFLOAT,VK_IMAGE_ASPECT_DEPTH_BIT,4,1,'d'},
    {GL_DEPTH32F_STENCIL8,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT,8,1,'s'},
    {GL_DEPTH24_STENCIL8,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT,8,1,'s'},
};
const FormatInfo* FormatOf(GLenum internal_format) { for (const auto& one : formats) if (one.gl == internal_format) return &one; return nullptr; }
const FormatInfo* FormatOf(VkFormat format) { for (const auto& one : formats) if (one.vk == format) return &one; return nullptr; }
VkFormat TexelFormatOf(GLenum internal_format) {
    if (internal_format == GL_RGB32F) return VK_FORMAT_R32G32B32_SFLOAT;
    const FormatInfo* format = FormatOf(internal_format);
    return format ? format->vk : VK_FORMAT_UNDEFINED;
}

static int ChannelsOf(GLenum format) {
    switch (format) {
    case GL_RED: case GL_RED_INTEGER: case GL_DEPTH_COMPONENT: return 1;
    case GL_RG: case GL_RG_INTEGER: return 2;
    case GL_RGB: case GL_BGR: return 3;
    case GL_RGBA: case GL_BGRA: case GL_RGBA_INTEGER: return 4;
    default: return 0;
    }
}
size_t PixelBytes(GLenum format,GLenum type) {
    switch (type) {
    case GL_UNSIGNED_SHORT_5_5_5_1: case GL_UNSIGNED_SHORT_4_4_4_4: return 2;
    case GL_UNSIGNED_BYTE: return size_t(ChannelsOf(format));
    case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT: return size_t(ChannelsOf(format))*2;
    case GL_FLOAT: case GL_UNSIGNED_INT: case GL_INT: return size_t(ChannelsOf(format))*4;
    default: return 0;
    }
}

static float HalfToFloat(uint16_t half) {
    const uint32_t sign = uint32_t(half & 0x8000u)<<16,exponent = half>>10 & 31u,mantissa = half & 1023u;
    uint32_t bits;
    if (exponent == 31) bits = sign|0x7f800000u|mantissa<<13;
    else if (exponent) bits = sign|(exponent+112)<<23|mantissa<<13;
    else { const float value = float(mantissa)*(1.f/16777216.f); return sign ? -value : value; }
    float value; std::memcpy(&value,&bits,4); return value;
}
static uint16_t FloatToHalf(float value) {
    uint32_t bits; std::memcpy(&bits,&value,4);
    const uint16_t sign = uint16_t(bits>>16 & 0x8000u); const uint32_t rest = bits & 0x7fffffffu;
    if (rest >= 0x7f800000u) return uint16_t(sign|0x7c00u|(rest > 0x7f800000u ? 0x200u : 0u));
    if (rest >= 0x477ff000u) return uint16_t(sign|0x7c00u);
    if (rest < 0x38800000u) return uint16_t(sign|uint16_t(std::lrintf(std::fabs(value)*16777216.f)));
    const uint32_t rounded = rest-0x38000000u; const uint32_t half = rounded>>13,left = rounded & 0x1fffu;
    return uint16_t(sign|(half+(left > 0x1000u || (left == 0x1000u && (half & 1u)))));
}

struct Texel { float f[4]; uint32_t u[4]; };

static bool Fetch(GLenum format,GLenum type,const uint8_t* from,Texel& texel) {
    for (int c = 0; c < 4; ++c) { texel.f[c] = c == 3 ? 1.f : 0.f; texel.u[c] = c == 3 ? 1u : 0u; }
    uint16_t packed;
    switch (type) {
    case GL_UNSIGNED_SHORT_5_5_5_1: std::memcpy(&packed,from,2);
        for (int c = 0; c < 3; ++c) texel.f[c] = float(packed>>(11-5*c) & 31)/31.f;
        texel.f[3] = float(packed & 1); return format == GL_RGBA;
    case GL_UNSIGNED_SHORT_4_4_4_4: std::memcpy(&packed,from,2);
        for (int c = 0; c < 4; ++c) texel.f[c] = float(packed>>(12-4*c) & 15)/15.f;
        return format == GL_RGBA;
    default: break;
    }
    const int channels = ChannelsOf(format); const bool reversed = format == GL_BGRA || format == GL_BGR;
    if (!channels) return false;
    for (int c = 0; c < channels; ++c) {
        const int into = reversed && c < 3 ? 2-c : c;
        switch (type) {
        case GL_UNSIGNED_BYTE: texel.f[into] = float(from[c])/255.f; texel.u[into] = from[c]; break;
        case GL_UNSIGNED_SHORT: { uint16_t v; std::memcpy(&v,from+c*2,2); texel.f[into] = float(v)/65535.f; texel.u[into] = v; break; }
        case GL_HALF_FLOAT: { uint16_t v; std::memcpy(&v,from+c*2,2); texel.f[into] = HalfToFloat(v); break; }
        case GL_FLOAT: std::memcpy(&texel.f[into],from+c*4,4); break;
        case GL_UNSIGNED_INT: case GL_INT: { uint32_t v; std::memcpy(&v,from+c*4,4); texel.u[into] = v; texel.f[into] = float(double(v)/4294967295.); break; }
        default: return false;
        }
    }
    return true;
}
static uint8_t Byte(float value) { return uint8_t(std::lrintf(std::max(0.f,std::min(value,1.f))*255.f)); }

bool ConvertIn(const FormatInfo& to,GLenum format,GLenum type,const void* from,size_t from_row,void* into,uint32_t width,uint32_t rows) {
    const size_t pixel = PixelBytes(format,type),row = size_t(width)*to.bytes;
    if (!pixel) return false;
    const bool same = (to.kind == 'u' && type == GL_UNSIGNED_BYTE && ChannelsOf(format) == to.channels && format != GL_BGRA) ||
        (to.kind == 'h' && type == GL_HALF_FLOAT && ChannelsOf(format) == to.channels) || (to.kind == 'f' && type == GL_FLOAT && ChannelsOf(format) == to.channels) ||
        ((to.kind == 'U' || to.kind == 'i') && (type == GL_UNSIGNED_INT || type == GL_INT) && ChannelsOf(format) == to.channels) || (to.kind == 'd' && type == GL_FLOAT);
    for (uint32_t y = 0; y < rows; ++y) {
        const uint8_t* source = static_cast<const uint8_t*>(from)+y*from_row; uint8_t* target = static_cast<uint8_t*>(into)+y*row;
        if (same) { std::memcpy(target,source,row); continue; }
        for (uint32_t x = 0; x < width; ++x,source += pixel,target += to.bytes) {
            Texel texel;
            if (!Fetch(format,type,source,texel)) return false;
            for (int c = 0; c < to.channels; ++c) switch (to.kind) {
            case 'u': target[c] = Byte(texel.f[c]); break;
            case 'h': { const uint16_t half = FloatToHalf(texel.f[c]); std::memcpy(target+c*2,&half,2); break; }
            case 'f': case 'd': std::memcpy(target+c*4,&texel.f[c],4); break;
            case 'U': case 'i': std::memcpy(target+c*4,&texel.u[c],4); break;
            default: return false;
            }
        }
    }
    return true;
}

bool ConvertOut(const FormatInfo& from,const void* texels,GLenum format,GLenum type,void* into,size_t into_row,uint32_t width,uint32_t rows) {
    const size_t pixel = PixelBytes(format,type); const int channels = ChannelsOf(format);
    if (!pixel || !channels || format == GL_BGR || format == GL_BGRA) return false;
    const bool depth = format == GL_DEPTH_COMPONENT; const size_t bytes = depth ? 4 : from.bytes;
    const bool same = !depth && ((from.kind == 'u' && type == GL_UNSIGNED_BYTE) || (from.kind == 'f' && type == GL_FLOAT) ||
        ((from.kind == 'U' || from.kind == 'i') && (type == GL_UNSIGNED_INT || type == GL_INT))) && channels == from.channels;
    const uint8_t* source = static_cast<const uint8_t*>(texels);
    for (uint32_t y = 0; y < rows; ++y) {
        uint8_t* target = static_cast<uint8_t*>(into)+y*into_row;
        if (same) { std::memcpy(target,source,size_t(width)*bytes); source += size_t(width)*bytes; continue; }
        for (uint32_t x = 0; x < width; ++x,source += bytes,target += pixel) {
            float value[4] = {0,0,0,1}; uint32_t whole[4] = {0,0,0,1};
            if (depth) std::memcpy(value,source,4);
            else for (int c = 0; c < from.channels; ++c) switch (from.kind) {
            case 'u': value[c] = float(source[c])/255.f; break;
            case 'p': { uint32_t all; std::memcpy(&all,source,4); value[c] = c == 3 ? float(all>>30)/3.f : float(all>>(10*c) & 1023)/1023.f; break; }
            case 'h': { uint16_t half; std::memcpy(&half,source+c*2,2); value[c] = HalfToFloat(half); break; }
            case 'f': case 'd': std::memcpy(&value[c],source+c*4,4); break;
            default: std::memcpy(&whole[c],source+c*4,4); break;
            }
            for (int c = 0; c < channels; ++c) switch (type) {
            case GL_UNSIGNED_BYTE: target[c] = Byte(value[c]); break;
            case GL_FLOAT: std::memcpy(target+c*4,&value[c],4); break;
            case GL_HALF_FLOAT: { const uint16_t half = FloatToHalf(value[c]); std::memcpy(target+c*2,&half,2); break; }
            case GL_UNSIGNED_INT: case GL_INT: std::memcpy(target+c*4,&whole[c],4); break;
            default: return false;
            }
        }
    }
    return true;
}

// ---- buffers -----------------------------------------------------------------------------------------------------------

static Buffer** Bound(GLenum target) {
    switch (target) {
    case GL_ARRAY_BUFFER: return &gl.array;
    case GL_ELEMENT_ARRAY_BUFFER: return &gl.vertex_array->elements;
    case GL_UNIFORM_BUFFER: return &gl.uniform;
    case GL_COPY_WRITE_BUFFER: return &gl.copy_write;
    case GL_SHADER_STORAGE_BUFFER: return &gl.shader_storage;
    case GL_TEXTURE_BUFFER: return &gl.texel;
    case GL_PIXEL_PACK_BUFFER: return &gl.pack;
    default: Unsupported("buffer target %x",target); return nullptr;
    }
}
static Buffer* At(GLenum target) {
    Buffer** bound = Bound(target);
    if (bound && !*bound) RaiseError(GL_INVALID_OPERATION);
    return bound ? *bound : nullptr;
}
static void ContentsMoved(const Buffer& buffer) {
    dirty |= (buffer.read_as & Buffer::AsVertices ? DirtyVertex : 0)|(buffer.read_as & Buffer::AsUniforms ? DirtyUniforms : 0);
    if (buffer.read_as & Buffer::InSets) BuffersMoved();
}

// Copies into memory that the card may be reading, or that only it can reach: ahead of the frame's drawing when that has not used it.
static void CopyInto(Backing* backing,VkDeviceSize offset,const void* data,VkDeviceSize size) {
    const RingPlace place = StagingRoom(size); std::memcpy(place.at,data,size_t(size));
    const bool in_main = backing->used_in_main == CurrentSerial();
    const VkCommandBuffer commands = in_main ? Main() : Uploads();
    VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; info.memoryBarrierCount = 1; info.pMemoryBarriers = &barrier;
    if (backing->used) {
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier2(commands,&info);
    }
    VkBufferCopy region = {place.offset,offset,size};
    vkCmdCopyBuffer(commands,place.backing->buffer,backing->buffer,1,&region);
    if (in_main) {
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier2(commands,&info);
        ++counts.main_uploads;
    }
    TouchBacking(backing,in_main);
    ++counts.uploads; counts.upload_bytes += size;
}

static bool Idle(const Backing* backing) { return backing->used <= dev.finished; }

static void Fill(Buffer& buffer,const void* data,GLsizeiptr size) {
    // New contents throughout: the old memory serves again if the card is done with it, and other memory does if not.
    const bool fits = buffer.backing && buffer.backing->size >= VkDeviceSize(size) && buffer.backing->size <= std::max<VkDeviceSize>(VkDeviceSize(size)*2,8192) && Idle(buffer.backing);
    if (!fits) {
        ReleaseBacking(buffer.backing);
        const bool still = buffer.usage == GL_STATIC_DRAW || buffer.usage == GL_DYNAMIC_COPY || buffer.usage == GL_STATIC_COPY || buffer.usage == GL_STREAM_COPY;
        buffer.backing = TakeBacking(VkDeviceSize(std::max<GLsizeiptr>(size,16)),!(still && size > 65536));
    }
    if (data && size) { if (buffer.backing->mapped) std::memcpy(buffer.backing->mapped,data,size_t(size)); else CopyInto(buffer.backing,0,data,VkDeviceSize(size)); }
    ContentsMoved(buffer);
}

Backing* BackingOf(Buffer& buffer) {
    if (!buffer.backing || buffer.stale) { Fill(buffer,buffer.shadow.empty() ? nullptr : buffer.shadow.data(),buffer.shadowed ? GLsizeiptr(buffer.shadow.size()) : buffer.size); buffer.stale = false; }
    return buffer.backing;
}

static void GLAD_API_PTR GenBuffers(GLsizei n,GLuint* names) { for (GLsizei i = 0; i < n; ++i) names[i] = buffers.add(); }

static void GLAD_API_PTR DeleteBuffers(GLsizei n,const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        Buffer* buffer = buffers.get(names[i]); if (!buffer) continue;
        for (Buffer** bound : {&gl.array,&gl.uniform,&gl.copy_write,&gl.shader_storage,&gl.texel,&gl.pack}) if (*bound == buffer) *bound = nullptr;
        for (auto& range : gl.uniforms) if (range.buffer == buffer) range = Range();
        for (auto& range : gl.storage) if (range.buffer == buffer) range = Range();
        for (auto& array : vertex_arrays.held) if (array) {
            if (array->elements == buffer) array->elements = nullptr;
            for (auto& attribute : array->attributes) if (attribute.buffer == buffer) { attribute.buffer = nullptr; ++array->version; }
        }
        for (auto& texture : textures.held) if (texture && texture->buffer == buffer) { texture->buffer = nullptr; ++texture->version; }
        ReleaseBacking(buffer->backing); ContentsMoved(*buffer);
        buffers.drop(names[i]);
    }
}

static void GLAD_API_PTR BindBuffer(GLenum target,GLuint name) {
    Buffer** bound = Bound(target); if (!bound) return;
    Buffer* const buffer = name ? buffers.get(name) : nullptr;
    if (name && !buffer) { RaiseError(GL_INVALID_OPERATION); return; }
    if (target == GL_ELEMENT_ARRAY_BUFFER && *bound != buffer) dirty |= DirtyVertex;
    *bound = buffer;
}

static void GLAD_API_PTR BindBufferRange(GLenum target,GLuint index,GLuint name,GLintptr offset,GLsizeiptr size) {
    Buffer* const buffer = name ? buffers.get(name) : nullptr;
    Range* range = nullptr;
    const bool uniform = target == GL_UNIFORM_BUFFER;
    if (uniform && index < MaxUniformBindings) { range = &gl.uniforms[index]; gl.uniform = buffer; }
    else if (target == GL_SHADER_STORAGE_BUFFER && index < MaxStorageBindings) { range = &gl.storage[index]; gl.shader_storage = buffer; }
    else { Unsupported("indexed buffer target %x at %u",target,index); return; }
    if (range->buffer == buffer && range->offset == offset && range->size == size) return;
    if (uniform) { dirty |= DirtyUniforms; if (range->in_sets) BuffersMoved(); } else BuffersMoved();
    const bool in_sets = range->in_sets;
    *range = Range(); range->buffer = buffer; range->offset = offset; range->size = size; range->in_sets = in_sets;
}
static void GLAD_API_PTR BindBufferBase(GLenum target,GLuint index,GLuint name) { BindBufferRange(target,index,name,0,0); }

static void GLAD_API_PTR BufferData(GLenum target,GLsizeiptr size,const void* data,GLenum usage) {
    Buffer* buffer = At(target); if (!buffer) return;
    if (buffer->immutable) { RaiseError(GL_INVALID_OPERATION); return; }
    buffer->size = size; buffer->usage = usage; ++buffer->version;
    // Small contents are kept here and sent through the ring with the draws that read them, unless the card is to write them.
    const bool little = size <= 16384 && target != GL_SHADER_STORAGE_BUFFER && target != GL_PIXEL_PACK_BUFFER;
    buffer->shadowed = buffer->stale = little;
    if (little) {
        if (data) buffer->shadow.assign(static_cast<const uint8_t*>(data),static_cast<const uint8_t*>(data)+size); else buffer->shadow.assign(size_t(size),0);
        ContentsMoved(*buffer);
        return;
    }
    buffer->shadow.clear(); buffer->shadow.shrink_to_fit();
    Fill(*buffer,data,size);
}

static void GLAD_API_PTR BufferSubData(GLenum target,GLintptr offset,GLsizeiptr size,const void* data) {
    Buffer* buffer = At(target); if (!buffer || size <= 0) return;
    if (offset < 0 || offset+size > buffer->size) { RaiseError(GL_INVALID_VALUE); return; }
    ++buffer->version;
    if (buffer->shadowed) { std::memcpy(buffer->shadow.data()+offset,data,size_t(size)); buffer->stale = true; ContentsMoved(*buffer); return; }
    Backing* backing = BackingOf(*buffer);
    if (backing->mapped && Idle(backing) && !backing->written_by_card) { std::memcpy(backing->mapped+offset,data,size_t(size)); return; }
    if (offset == 0 && size == buffer->size && !buffer->immutable) { Fill(*buffer,data,size); return; }
    CopyInto(backing,VkDeviceSize(offset),data,VkDeviceSize(size));
}

static void GLAD_API_PTR BufferStorage(GLenum target,GLsizeiptr size,const void* data,GLbitfield) {
    Buffer* buffer = At(target); if (!buffer) return;
    ReleaseBacking(buffer->backing);
    buffer->size = size; buffer->usage = GL_STREAM_DRAW; buffer->shadowed = buffer->stale = false; buffer->shadow.clear(); buffer->immutable = true;
    buffer->backing = TakeBacking(VkDeviceSize(size),true);
    if (data) std::memcpy(buffer->backing->mapped,data,size_t(size));
    ContentsMoved(*buffer);
}

static void ReadBuffer(Buffer& buffer,GLintptr offset,GLsizeiptr size,void* into) {
    if (buffer.shadowed) { std::memcpy(into,buffer.shadow.data()+offset,size_t(size)); return; }
    Backing* from = BackingOf(buffer),*back = TakeBacking(VkDeviceSize(size),true,true);
    const VkCommandBuffer commands = Main();
    VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT|VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; info.memoryBarrierCount = 1; info.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(commands,&info);
    VkBufferCopy region = {VkDeviceSize(offset),0,VkDeviceSize(size)};
    vkCmdCopyBuffer(commands,from->buffer,back->buffer,1,&region);
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT; barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    vkCmdPipelineBarrier2(commands,&info);
    TouchBacking(from,true); TouchBacking(back,true);
    Submit(); WaitFor(dev.submitted);
    vmaInvalidateAllocation(dev.allocator,back->allocation,0,VkDeviceSize(size));
    std::memcpy(into,back->mapped,size_t(size));
    ReleaseBacking(back);
}
static void GLAD_API_PTR GetBufferSubData(GLenum target,GLintptr offset,GLsizeiptr size,void* into) {
    Buffer* buffer = At(target); if (!buffer || size <= 0) return;
    if (offset < 0 || offset+size > buffer->size) { RaiseError(GL_INVALID_VALUE); return; }
    ReadBuffer(*buffer,offset,size,into);
}

static void* GLAD_API_PTR MapBufferRange(GLenum target,GLintptr offset,GLsizeiptr length,GLbitfield access) {
    Buffer* buffer = At(target); if (!buffer || buffer->map || offset < 0 || offset+length > buffer->size) { RaiseError(GL_INVALID_OPERATION); return nullptr; }
    buffer->map_offset = offset; buffer->map_length = length;
    if (buffer->immutable || (access & GL_MAP_UNSYNCHRONIZED_BIT)) {
        Backing* backing = BackingOf(*buffer);
        if (backing->mapped && !(access & GL_MAP_READ_BIT)) { buffer->shadowed = buffer->stale = false; buffer->map_temporary = false; return buffer->map = backing->mapped+offset; }
    }
    // Any other way of mapping goes by a copy: read now if it is to be read, written back when it is let go.
    uint8_t* const copy = new uint8_t[size_t(std::max<GLsizeiptr>(length,1))];
    if (access & GL_MAP_READ_BIT || !(access & (GL_MAP_INVALIDATE_RANGE_BIT|GL_MAP_INVALIDATE_BUFFER_BIT))) ReadBuffer(*buffer,offset,length,copy);
    buffer->map_temporary = true; buffer->map = copy;
    if (!(access & GL_MAP_WRITE_BIT)) buffer->map_length = 0;
    return copy;
}
static GLboolean GLAD_API_PTR UnmapBuffer(GLenum target) {
    Buffer* buffer = At(target); if (!buffer || !buffer->map) { RaiseError(GL_INVALID_OPERATION); return GL_FALSE; }
    void* const map = buffer->map; buffer->map = nullptr;
    if (buffer->map_temporary) {
        if (buffer->map_length) BufferSubData(target,buffer->map_offset,buffer->map_length,map);
        delete[] static_cast<uint8_t*>(map);
    }
    return GL_TRUE;
}

static void GLAD_API_PTR ClearBufferData(GLenum target,GLenum format,GLenum,GLenum type,const void* data) {
    Buffer* buffer = At(target); if (!buffer) return;
    if (format != GL_R32UI || type != GL_UNSIGNED_INT) { Unsupported("clearing a buffer as format %x",format); return; }
    uint32_t value = 0; if (data) std::memcpy(&value,data,4);
    if (buffer->shadowed) { for (size_t i = 0; i+4 <= buffer->shadow.size(); i += 4) std::memcpy(buffer->shadow.data()+i,&value,4); buffer->stale = true; ++buffer->version; ContentsMoved(*buffer); return; }
    ReleaseBacking(buffer->backing);
    buffer->backing = TakeBacking(VkDeviceSize(buffer->size),false);
    const VkCommandBuffer commands = Uploads();
    if (buffer->backing->used) {   // memory that served something before
        VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT; barrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; info.memoryBarrierCount = 1; info.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commands,&info);
    }
    vkCmdFillBuffer(commands,buffer->backing->buffer,0,VK_WHOLE_SIZE,value);
    TouchBacking(buffer->backing,false);
    ContentsMoved(*buffer);
}
static GLboolean GLAD_API_PTR IsBuffer(GLuint name) { return name && buffers.get(name) ? GL_TRUE : GL_FALSE; }

// ---- textures ----------------------------------------------------------------------------------------------------------

static Texture** Slot(Unit& unit,GLenum target) {
    switch (target) {
    case GL_TEXTURE_2D: return &unit.tex_2d;
    case GL_TEXTURE_2D_ARRAY: return &unit.tex_array;
    case GL_TEXTURE_3D: return &unit.tex_3d;
    case GL_TEXTURE_2D_MULTISAMPLE: return &unit.tex_ms;
    case GL_TEXTURE_BUFFER: return &unit.tex_buffer;
    default: Unsupported("texture target %x",target); return nullptr;
    }
}
static Texture* TextureAt(GLenum target) {
    Texture** slot = Slot(gl.units[gl.active],target);
    if (slot && !*slot) RaiseError(GL_INVALID_OPERATION);
    return slot ? *slot : nullptr;
}
static void TextureChanged(Texture& texture) { ++texture.version; TexturesMoved(); if (texture.target == GL_TEXTURE_BUFFER) BuffersMoved(); }

static void GLAD_API_PTR GenTextures(GLsizei n,GLuint* names) { for (GLsizei i = 0; i < n; ++i) names[i] = textures.add(); }
static void GLAD_API_PTR DeleteTextures(GLsizei n,const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        Texture* texture = textures.get(names[i]); if (!texture) continue;
        for (auto& unit : gl.units) for (Texture** slot : {&unit.tex_2d,&unit.tex_array,&unit.tex_3d,&unit.tex_ms,&unit.tex_buffer}) if (*slot == texture) *slot = nullptr;
        for (auto& unit : gl.images) if (unit.texture == texture) unit = ImageUnit();
        bool attached = false;
        for (auto& framebuffer : framebuffers.held) if (framebuffer) {
            for (auto& color : framebuffer->colors) if (color.texture == texture) { color = Attachment(); attached = true; }
            if (framebuffer->depth.texture == texture) { framebuffer->depth = Attachment(); attached = true; }
            if (framebuffer->stencil.texture == texture) { framebuffer->stencil = Attachment(); attached = true; }
        }
        if (attached || (texture->image && texture->image->used_in_main == CurrentSerial())) { FlushClears(); if (InPass()) EndPass(); dirty |= DirtyTarget; }
        ReleaseImage(texture->image);
        textures.drop(names[i]);
        TexturesMoved(); BuffersMoved();
    }
}
static GLboolean GLAD_API_PTR IsTexture(GLuint name) { const Texture* texture = name ? textures.get(name) : nullptr; return texture && texture->target ? GL_TRUE : GL_FALSE; }
static void GLAD_API_PTR ActiveTexture(GLenum unit) {
    if (unit < GL_TEXTURE0 || unit >= GL_TEXTURE0+MaxUnits) { Unsupported("texture unit %u",unit-GL_TEXTURE0); return; }
    gl.active = int(unit-GL_TEXTURE0);
}
static void GLAD_API_PTR BindTexture(GLenum target,GLuint name) {
    Texture** slot = Slot(gl.units[gl.active],target); if (!slot) return;
    Texture* const texture = name ? textures.get(name) : nullptr;
    if (name && !texture) { RaiseError(GL_INVALID_OPERATION); return; }
    if (texture && !texture->target) {
        texture->target = target;
        if (target == GL_TEXTURE_2D_MULTISAMPLE) texture->sampler.min_filter = texture->sampler.mag_filter = GL_NEAREST;
    }
    if (*slot == texture) return;
    *slot = texture; UnitMoved(gl.active);
}

static VkImageLayout RestingLayout(const Image*) { return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; }

static void LevelBarrier(VkCommandBuffer commands,Image* image,uint32_t level,uint32_t levels,VkImageLayout from,VkImageLayout to,VkPipelineStageFlags2 from_stage,VkAccessFlags2 from_access,
        VkPipelineStageFlags2 to_stage,VkAccessFlags2 to_access) {
    VkImageMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = from_stage; barrier.srcAccessMask = from_access; barrier.dstStageMask = to_stage; barrier.dstAccessMask = to_access;
    barrier.oldLayout = from; barrier.newLayout = to; barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image->image; barrier.subresourceRange = {image->aspects,level,levels,0,VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; info.imageMemoryBarrierCount = 1; info.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(commands,&info);
}
static void Settled(Image* image) {   // as Uploads leaves an image: seen by all that follows
    LayoutsMoved();
    image->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; image->write_stages = 0; image->write_access = 0; image->read_stages = ReadingStages;
    image->used = CurrentSerial();
}

struct Region { uint32_t level,layer,layers; VkOffset3D at; VkExtent3D size; VkDeviceSize offset; };

// Texels that stand in the staging room, into an image: before the frame's drawing if that has not used it yet.
static void CopyToImage(Image* image,const RingPlace& place,const Region* regions,size_t count,VkDeviceSize bytes) {
    std::vector<VkBufferImageCopy> copies(count);
    for (size_t i = 0; i < count; ++i) {
        copies[i] = {}; copies[i].bufferOffset = place.offset+regions[i].offset;
        copies[i].imageSubresource = {image->aspects & VK_IMAGE_ASPECT_DEPTH_BIT ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : image->aspects,regions[i].level,regions[i].layer,regions[i].layers};
        copies[i].imageOffset = regions[i].at; copies[i].imageExtent = regions[i].size;
    }
    ++counts.uploads; counts.upload_bytes += bytes;
    if (image->used_in_main == CurrentSerial()) {
        Use(image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vkCmdCopyBufferToImage(Main(),place.backing->buffer,image->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,uint32_t(count),copies.data());
        ++counts.main_uploads;
        return;
    }
    const VkCommandBuffer commands = Uploads();
    LevelBarrier(commands,image,0,VK_REMAINING_MIP_LEVELS,image->layout,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,image->used ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : 0,
        image->used ? VK_ACCESS_2_MEMORY_WRITE_BIT : 0,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
    vkCmdCopyBufferToImage(commands,place.backing->buffer,image->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,uint32_t(count),copies.data());
    LevelBarrier(commands,image,0,VK_REMAINING_MIP_LEVELS,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,RestingLayout(image),VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_READ_BIT);
    Settled(image);
}

static uint32_t ChainOf(uint32_t width,uint32_t height,uint32_t depth) { uint32_t levels = 1,side = std::max(width,std::max(height,depth)); while (side >>= 1) ++levels; return levels; }

Image* ImageOf(Texture& texture,VkImageUsageFlags usage) {
    if (texture.target == GL_TEXTURE_BUFFER || !texture.format || texture.levels.empty() || !texture.levels[0].given) return nullptr;
    const auto& first = texture.levels[0];
    const bool volume = texture.target == GL_TEXTURE_3D,array = texture.target == GL_TEXTURE_2D_ARRAY;
    texture.wanted |= usage;
    const auto level_size = [&](uint32_t size,uint32_t level) { return std::max(1u,size>>level); };
    uint32_t levels = 1;
    if (texture.full_chain) levels = ChainOf(first.width,first.height,volume ? first.depth : 1);
    else while (levels < texture.levels.size() && texture.levels[levels].given && texture.levels[levels].width == level_size(first.width,levels) &&
        texture.levels[levels].height == level_size(first.height,levels)) ++levels;
    levels = std::min(levels,ChainOf(first.width,first.height,volume ? first.depth : 1));
    Image*& image = texture.image;
    if (image && (image->width != first.width || image->height != first.height || image->format != texture.format->vk ||
        (volume ? image->depth : image->layers) != (volume || array ? first.depth : 1))) { ReleaseImage(image); TextureChanged(texture); }
    if (!image || image->levels < levels || (image->usage & texture.wanted) != texture.wanted) {
        ImageDesc desc = {};
        desc.type = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D; desc.format = texture.format->vk; desc.width = first.width; desc.height = first.height;
        desc.depth = volume ? first.depth : 1; desc.layers = array ? first.depth : 1; desc.levels = std::max(levels,image ? image->levels : 1u); desc.samples = VkSampleCountFlagBits(texture.samples);
        desc.usage = VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|texture.wanted;
        Image* made = NewImage(desc);
        if (image) {   // what the old one holds goes over
            if (image->layout != VK_IMAGE_LAYOUT_UNDEFINED) {
                Use(image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
                Use(made,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
                std::vector<VkImageCopy> copies;
                for (uint32_t level = 0; level < image->levels; ++level) {
                    VkImageCopy copy = {}; copy.srcSubresource = copy.dstSubresource = {image->aspects,level,0,image->layers};
                    copy.extent = {level_size(image->width,level),level_size(image->height,level),level_size(image->depth,level)}; copies.push_back(copy);
                }
                vkCmdCopyImage(Main(),image->image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,made->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,uint32_t(copies.size()),copies.data());
            }
            ReleaseImage(image);
        }
        image = made;
        TextureChanged(texture);
    }
    // Texels that were waiting for the image to exist.
    std::vector<Region> regions; VkDeviceSize bytes = 0;
    for (uint32_t level = 0; level < levels && level < texture.levels.size(); ++level) if (texture.levels[level].waiting) {
        const auto& one = texture.levels[level];
        regions.push_back({level,0,array ? one.depth : 1u,{0,0,0},{one.width,one.height,volume ? one.depth : 1u},bytes});
        bytes += (one.texels.size()+15)/16*16;
    }
    if (!regions.empty()) {
        const RingPlace place = StagingRoom(bytes);
        for (const auto& region : regions) { auto& one = texture.levels[region.level]; std::memcpy(place.at+region.offset,one.texels.data(),one.texels.size()); one.waiting = false; std::vector<uint8_t>().swap(one.texels); }
        CopyToImage(image,place,regions.data(),regions.size(),bytes);
    }
    return image;
}

static size_t RowOf(GLenum format,GLenum type,GLsizei width) {
    const size_t bytes = PixelBytes(format,type)*size_t(gl.unpack_row ? gl.unpack_row : width),alignment = size_t(gl.unpack_alignment);
    return (bytes+alignment-1)/alignment*alignment;
}

static void SetLevel(Texture& texture,GLint level,GLint internal_format,GLsizei width,GLsizei height,GLsizei depth,GLenum format,GLenum type,const void* pixels) {
    const FormatInfo* to = FormatOf(GLenum(internal_format));
    if (!to) { Unsupported("texture format %x",internal_format); return; }
    if (level < 0 || level > 15 || width < 0 || height < 0) { RaiseError(GL_INVALID_VALUE); return; }
    if (level == 0 && (texture.format != to || texture.levels.empty() || texture.levels[0].width != uint32_t(width) || texture.levels[0].height != uint32_t(height) || texture.levels[0].depth != uint32_t(depth))) {
        if (texture.image && texture.image->used_in_main == CurrentSerial()) { FlushClears(); if (InPass()) EndPass(); dirty |= DirtyTarget; }
        ReleaseImage(texture.image); texture.full_chain = false;
        texture.format = to;
        // The other levels no longer fit the first; those given again will.
        for (auto& other : texture.levels) other = Texture::Level();
        dirty |= DirtyTarget;
    }
    if (!texture.format) texture.format = to;
    if (texture.levels.size() <= size_t(level)) texture.levels.resize(size_t(level)+1);
    auto& one = texture.levels[size_t(level)];
    one.width = uint32_t(width); one.height = uint32_t(height); one.depth = uint32_t(depth); one.given = width > 0 && height > 0 && depth > 0;
    if (pixels && one.given) {
        const size_t row = RowOf(format,type,width);
        one.texels.resize(size_t(width)*height*depth*to->bytes);
        if (!ConvertIn(*to,format,type,pixels,row,one.texels.data(),uint32_t(width),uint32_t(height)*uint32_t(depth))) Unsupported("texels of format %x type %x into %x",format,type,internal_format);
        one.waiting = true;
    } else { one.waiting = false; std::vector<uint8_t>().swap(one.texels); }
    TextureChanged(texture);
}
static void GLAD_API_PTR TexImage2D(GLenum target,GLint level,GLint internal_format,GLsizei width,GLsizei height,GLint,GLenum format,GLenum type,const void* pixels) {
    if (Texture* texture = TextureAt(target)) SetLevel(*texture,level,internal_format,width,height,1,format,type,pixels);
}
static void GLAD_API_PTR TexImage3D(GLenum target,GLint level,GLint internal_format,GLsizei width,GLsizei height,GLsizei depth,GLint,GLenum format,GLenum type,const void* pixels) {
    if (Texture* texture = TextureAt(target)) SetLevel(*texture,level,internal_format,width,height,depth,format,type,pixels);
}
static VkSampleCountFlagBits SamplesFor(GLsizei wanted) {
    const VkSampleCountFlags can = dev.properties.limits.framebufferColorSampleCounts & dev.properties.limits.framebufferDepthSampleCounts;
    uint32_t samples = 1; while (samples < uint32_t(std::max(1,wanted))) samples <<= 1;
    while (samples > 1 && !(can & samples)) samples >>= 1;
    return VkSampleCountFlagBits(samples);
}
static void GLAD_API_PTR TexImage2DMultisample(GLenum target,GLsizei samples,GLenum internal_format,GLsizei width,GLsizei height,GLboolean) {
    Texture* texture = TextureAt(target); if (!texture) return;
    if (texture->samples != uint32_t(SamplesFor(samples))) ReleaseImage(texture->image);
    texture->samples = uint32_t(SamplesFor(samples));
    SetLevel(*texture,0,GLint(internal_format),width,height,1,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
}

static void SetPart(Texture& texture,GLint level,GLint x,GLint y,GLint z,GLsizei width,GLsizei height,GLsizei depth,GLenum format,GLenum type,const void* pixels) {
    if (width <= 0 || height <= 0 || depth <= 0 || !pixels) return;
    if (size_t(level) >= texture.levels.size() || !texture.levels[size_t(level)].given || x < 0 || y < 0 || z < 0 || uint32_t(x+width) > texture.levels[size_t(level)].width ||
        uint32_t(y+height) > texture.levels[size_t(level)].height || uint32_t(z+depth) > texture.levels[size_t(level)].depth) { RaiseError(GL_INVALID_VALUE); return; }
    auto& one = texture.levels[size_t(level)];
    const size_t row = RowOf(format,type,width);
    const uint8_t* const from = static_cast<const uint8_t*>(pixels)+size_t(gl.unpack_skip_rows)*row+size_t(gl.unpack_skip_pixels)*PixelBytes(format,type);
    if (one.waiting && x == 0 && y == 0 && z == 0 && uint32_t(width) == one.width && uint32_t(height) == one.height && uint32_t(depth) == one.depth) {
        ConvertIn(*texture.format,format,type,from,row,one.texels.data(),uint32_t(width),uint32_t(height)*uint32_t(depth)); return;
    }
    Image* const image = ImageOf(texture,0);
    if (!image || uint32_t(level) >= image->levels) { RaiseError(GL_INVALID_OPERATION); return; }
    const VkDeviceSize bytes = VkDeviceSize(width)*height*depth*texture.format->bytes;
    const RingPlace place = StagingRoom(bytes);
    if (!ConvertIn(*texture.format,format,type,from,row,place.at,uint32_t(width),uint32_t(height)*uint32_t(depth))) { Unsupported("texels of format %x type %x",format,type); return; }
    const bool volume = texture.target == GL_TEXTURE_3D;
    const Region region = {uint32_t(level),volume ? 0u : uint32_t(z),volume ? 1u : uint32_t(depth),{x,y,volume ? z : 0},{uint32_t(width),uint32_t(height),volume ? uint32_t(depth) : 1u},0};
    CopyToImage(image,place,&region,1,bytes);
}
static void GLAD_API_PTR TexSubImage2D(GLenum target,GLint level,GLint x,GLint y,GLsizei width,GLsizei height,GLenum format,GLenum type,const void* pixels) {
    if (Texture* texture = TextureAt(target)) SetPart(*texture,level,x,y,0,width,height,1,format,type,pixels);
}
static void GLAD_API_PTR TexSubImage3D(GLenum target,GLint level,GLint x,GLint y,GLint z,GLsizei width,GLsizei height,GLsizei depth,GLenum format,GLenum type,const void* pixels) {
    if (Texture* texture = TextureAt(target)) SetPart(*texture,level,x,y,z,width,height,depth,format,type,pixels);
}

static void GLAD_API_PTR GenerateMipmap(GLenum target) {
    Texture* texture = TextureAt(target); if (!texture || texture->levels.empty()) return;
    texture->full_chain = true;
    const uint32_t levels = ChainOf(texture->levels[0].width,texture->levels[0].height,1);
    texture->levels.resize(levels);
    for (uint32_t level = 1; level < levels; ++level) {
        auto& one = texture->levels[level]; one.width = std::max(1u,texture->levels[0].width>>level); one.height = std::max(1u,texture->levels[0].height>>level); one.depth = texture->levels[0].depth;
        one.given = true; one.waiting = false; std::vector<uint8_t>().swap(one.texels);
    }
    Image* const image = ImageOf(*texture,0); if (!image || levels < 2) return;
    const bool in_main = image->used_in_main == CurrentSerial();
    VkCommandBuffer commands;
    if (in_main) { Use(image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT); commands = Main(); }
    else { commands = Uploads(); LevelBarrier(commands,image,0,VK_REMAINING_MIP_LEVELS,image->layout,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_WRITE_BIT,
        VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT|VK_ACCESS_2_TRANSFER_READ_BIT); }
    for (uint32_t level = 1; level < image->levels; ++level) {
        LevelBarrier(commands,image,level-1,1,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
        VkImageBlit blit = {}; blit.srcSubresource = {image->aspects,level-1,0,image->layers}; blit.dstSubresource = {image->aspects,level,0,image->layers};
        blit.srcOffsets[1] = {int32_t(std::max(1u,image->width>>(level-1))),int32_t(std::max(1u,image->height>>(level-1))),1};
        blit.dstOffsets[1] = {int32_t(std::max(1u,image->width>>level)),int32_t(std::max(1u,image->height>>level)),1};
        vkCmdBlitImage(commands,image->image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,image->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_LINEAR);
    }
    LevelBarrier(commands,image,image->levels-1,1,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
    if (in_main) { image->layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; image->write_stages = VK_PIPELINE_STAGE_2_TRANSFER_BIT; image->write_access = VK_ACCESS_2_TRANSFER_WRITE_BIT; image->read_stages = VK_PIPELINE_STAGE_2_TRANSFER_BIT; }
    else {
        LevelBarrier(commands,image,0,VK_REMAINING_MIP_LEVELS,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,RestingLayout(image),VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_READ_BIT);
        Settled(image);
    }
    TextureChanged(*texture);
}

static void SetSampler(SamplerState& state,GLenum what,float value) {
    const GLenum word = GLenum(GLint(value));
    switch (what) {
    case GL_TEXTURE_MIN_FILTER: state.min_filter = word; break;
    case GL_TEXTURE_MAG_FILTER: state.mag_filter = word; break;
    case GL_TEXTURE_WRAP_S: state.wrap_s = word; break;
    case GL_TEXTURE_WRAP_T: state.wrap_t = word; break;
    case GL_TEXTURE_WRAP_R: state.wrap_r = word; break;
    case GL_TEXTURE_COMPARE_MODE: state.compare_mode = word; break;
    case GL_TEXTURE_COMPARE_FUNC: state.compare_func = word; break;
    case GL_TEXTURE_MAX_ANISOTROPY_EXT: state.anisotropy = value; break;
    case GL_TEXTURE_LOD_BIAS: state.lod_bias = value; break;
    case GL_TEXTURE_MIN_LOD: state.min_lod = value; break;
    case GL_TEXTURE_MAX_LOD: state.max_lod = value; break;
    default: Unsupported("sampler parameter %x",what); return;
    }
    state.made = VK_NULL_HANDLE; TexturesMoved();
}
static float Asked(const SamplerState& state,GLenum what) {
    switch (what) {
    case GL_TEXTURE_MIN_FILTER: return float(state.min_filter); case GL_TEXTURE_MAG_FILTER: return float(state.mag_filter);
    case GL_TEXTURE_WRAP_S: return float(state.wrap_s); case GL_TEXTURE_WRAP_T: return float(state.wrap_t); case GL_TEXTURE_WRAP_R: return float(state.wrap_r);
    case GL_TEXTURE_COMPARE_MODE: return float(state.compare_mode); case GL_TEXTURE_COMPARE_FUNC: return float(state.compare_func);
    case GL_TEXTURE_MAX_ANISOTROPY_EXT: return state.anisotropy; case GL_TEXTURE_LOD_BIAS: return state.lod_bias; default: return -1;
    }
}
static void GLAD_API_PTR TexParameterf(GLenum target,GLenum what,GLfloat value) {
    Texture* texture = TextureAt(target); if (!texture) return;
    if (what == GL_TEXTURE_MAX_LEVEL || what == GL_TEXTURE_BASE_LEVEL) {
        int& level = what == GL_TEXTURE_MAX_LEVEL ? texture->max_level : texture->base_level;
        if (level != int(value)) { level = int(value); TextureChanged(*texture); }
        return;
    }
    if (Asked(texture->sampler,what) != value) SetSampler(texture->sampler,what,value);
}
static void GLAD_API_PTR TexParameteri(GLenum target,GLenum what,GLint value) { TexParameterf(target,what,float(value)); }
static void GLAD_API_PTR GenSamplers(GLsizei n,GLuint* names) { for (GLsizei i = 0; i < n; ++i) names[i] = samplers.add(); }
static void GLAD_API_PTR DeleteSamplers(GLsizei n,const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) if (SamplerObject* sampler = samplers.get(names[i])) {
        for (auto& unit : gl.units) if (unit.sampler == sampler) unit.sampler = nullptr;
        samplers.drop(names[i]); TexturesMoved();
    }
}
static void GLAD_API_PTR BindSampler(GLuint unit,GLuint name) {
    if (unit >= MaxUnits) { Unsupported("sampler at unit %u",unit); return; }
    SamplerObject* const sampler = name ? samplers.get(name) : nullptr;
    if (gl.units[unit].sampler == sampler) return;
    gl.units[unit].sampler = sampler; UnitMoved(int(unit));
}
static void GLAD_API_PTR SamplerParameterf(GLuint name,GLenum what,GLfloat value) { if (SamplerObject* sampler = samplers.get(name)) if (Asked(sampler->state,what) != value) SetSampler(sampler->state,what,value); }
static void GLAD_API_PTR SamplerParameteri(GLuint name,GLenum what,GLint value) { SamplerParameterf(name,what,float(value)); }

struct MadeSampler { SamplerState state; VkSampler sampler; uint64_t id; };
static std::vector<MadeSampler> made_samplers;

VkSampler SamplerOf(SamplerState& state,uint64_t& id) {
    if (state.made) { id = state.made_id; return state.made; }
    for (const auto& one : made_samplers) {
        const SamplerState& other = one.state;
        if (other.min_filter == state.min_filter && other.mag_filter == state.mag_filter && other.wrap_s == state.wrap_s && other.wrap_t == state.wrap_t && other.wrap_r == state.wrap_r &&
            other.compare_mode == state.compare_mode && other.compare_func == state.compare_func && other.anisotropy == state.anisotropy && other.lod_bias == state.lod_bias &&
            other.min_lod == state.min_lod && other.max_lod == state.max_lod) { state.made = one.sampler; state.made_id = id = one.id; return one.sampler; }
    }
    const auto wrap = [](GLenum mode) { return mode == GL_REPEAT ? VK_SAMPLER_ADDRESS_MODE_REPEAT : mode == GL_MIRRORED_REPEAT ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT :
        mode == GL_CLAMP_TO_BORDER ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; };
    VkSamplerCreateInfo info = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    const bool mips = state.min_filter != GL_NEAREST && state.min_filter != GL_LINEAR;
    info.magFilter = state.mag_filter == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = state.min_filter == GL_LINEAR || state.min_filter == GL_LINEAR_MIPMAP_LINEAR || state.min_filter == GL_LINEAR_MIPMAP_NEAREST ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = state.min_filter == GL_LINEAR_MIPMAP_LINEAR || state.min_filter == GL_NEAREST_MIPMAP_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = wrap(state.wrap_s); info.addressModeV = wrap(state.wrap_t); info.addressModeW = wrap(state.wrap_r);
    info.mipLodBias = std::max(-dev.properties.limits.maxSamplerLodBias,std::min(state.lod_bias,dev.properties.limits.maxSamplerLodBias));
    if (state.anisotropy > 1 && dev.features.anisotropy) { info.anisotropyEnable = VK_TRUE; info.maxAnisotropy = std::min(state.anisotropy,dev.properties.limits.maxSamplerAnisotropy); }
    if (state.compare_mode == GL_COMPARE_REF_TO_TEXTURE) { info.compareEnable = VK_TRUE; info.compareOp = CompareOf(state.compare_func); }
    info.minLod = mips ? std::max(0.f,state.min_lod) : 0.f; info.maxLod = mips ? std::max(info.minLod,state.max_lod) : .25f;
    info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    MadeSampler made; made.state = state; made.id = NewId();
    Check(vkCreateSampler(dev.device,&info,nullptr,&made.sampler),"making a sampler");
    made_samplers.push_back(made);
    state.made = made.sampler; state.made_id = id = made.id;
    return made.sampler;
}

static void GLAD_API_PTR TexBuffer(GLenum target,GLenum internal_format,GLuint name) {
    Texture* texture = TextureAt(target); if (!texture) return;
    texture->buffer = name ? buffers.get(name) : nullptr; texture->buffer_format = TexelFormatOf(internal_format);
    if (texture->buffer_format == VK_FORMAT_UNDEFINED) Unsupported("buffer texture of format %x",internal_format);
    TextureChanged(*texture);
}

static void StoreOut(const FormatInfo& format,const std::vector<uint8_t>& texels,GLenum gl_format,GLenum type,void* into,uint32_t width,uint32_t rows) {
    const size_t pixel = PixelBytes(gl_format,type),alignment = size_t(gl.pack_alignment);
    const size_t row = (pixel*size_t(gl.pack_row ? gl.pack_row : GLint(width))+alignment-1)/alignment*alignment;
    const size_t start = size_t(gl.pack_skip_rows)*row+size_t(gl.pack_skip_pixels)*pixel;
    if (gl.pack) {
        Buffer* const buffer = gl.pack; const size_t offset = reinterpret_cast<size_t>(into);
        std::vector<uint8_t> held(row*rows);
        if (!ConvertOut(format,texels.data(),gl_format,type,held.data(),row,width,rows)) { Unsupported("reading as format %x type %x",gl_format,type); return; }
        for (uint32_t y = 0; y < rows; ++y) BufferSubData(GL_PIXEL_PACK_BUFFER,GLintptr(offset+start+y*row),GLsizeiptr(pixel*width),held.data()+y*row);
        (void)buffer;
        return;
    }
    if (!ConvertOut(format,texels.data(),gl_format,type,static_cast<uint8_t*>(into)+start,row,width,rows)) Unsupported("reading as format %x type %x",gl_format,type);
}

static void GLAD_API_PTR GetTexImage(GLenum target,GLint level,GLenum format,GLenum type,void* into) {
    Texture* texture = TextureAt(target); if (!texture) return;
    Image* const image = ImageOf(*texture,0); if (!image || uint32_t(level) >= image->levels) { RaiseError(GL_INVALID_OPERATION); return; }
    const VkExtent3D size = {std::max(1u,image->width>>level),std::max(1u,image->height>>level),std::max(1u,image->depth>>level)};
    std::vector<uint8_t> texels;
    ReadImage(image,image->aspects & VK_IMAGE_ASPECT_DEPTH_BIT ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : image->aspects,uint32_t(level),0,image->layers,{0,0,0},size,texels);
    StoreOut(*texture->format,texels,format,type,into,size.width,size.height*size.depth*image->layers);
}

static void GLAD_API_PTR BindImageTexture(GLuint unit,GLuint name,GLint level,GLboolean layered,GLint layer,GLenum,GLenum) {
    if (unit >= MaxImageUnits) { Unsupported("image unit %u",unit); return; }
    ImageUnit& bound = gl.images[unit];
    bound.texture = name ? textures.get(name) : nullptr; bound.level = level; bound.layered = layered != GL_FALSE; bound.layer = layer;
    if (bound.texture) bound.texture->wanted |= VK_IMAGE_USAGE_STORAGE_BIT;
    BuffersMoved();
}

// ---- framebuffers ------------------------------------------------------------------------------------------------------

static Framebuffer window_buffer; static Renderbuffer window_color,window_depth;

void FitWindowBuffer() {
    RECT client = {}; GetClientRect(dev.window,&client);
    const uint32_t width = uint32_t(std::max<LONG>(1,client.right)),height = uint32_t(std::max<LONG>(1,client.bottom));
    const FormatInfo* const wanted = FormatOf(GLenum(dev.hdr.on ? GL_RGB10_A2 : GL_RGBA8));
    if (window_color.image && window_color.width == width && window_color.height == height && window_color.format == wanted) return;
    if (window_color.image && !(client.right && client.bottom)) return;   // minimised: the old size stays
    FlushClears(); if (InPass()) EndPass();
    ReleaseImage(window_color.image); ReleaseImage(window_depth.image);
    window_color.format = wanted; window_depth.format = FormatOf(GLenum(GL_DEPTH_COMPONENT32F));
    window_color.width = window_depth.width = width; window_color.height = window_depth.height = height;
    window_buffer.colors[0] = Attachment(); window_buffer.colors[0].renderbuffer = &window_color; window_buffer.depth.renderbuffer = &window_depth;
    ImageOf(window_color);
    dirty |= DirtyTarget;
}
Framebuffer* WindowBuffer() { if (!window_color.image) FitWindowBuffer(); return &window_buffer; }

Image* ImageOf(Renderbuffer& renderbuffer) {
    if (renderbuffer.image || !renderbuffer.format || !renderbuffer.width || !renderbuffer.height) return renderbuffer.image;
    ImageDesc desc = {}; desc.type = VK_IMAGE_TYPE_2D; desc.format = renderbuffer.format->vk; desc.width = renderbuffer.width; desc.height = renderbuffer.height; desc.depth = desc.levels = desc.layers = 1;
    desc.samples = VkSampleCountFlagBits(renderbuffer.samples);
    desc.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|(renderbuffer.format->aspects & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    return renderbuffer.image = NewImage(desc);
}
Image* ImageOf(const Attachment& attachment,VkImageUsageFlags usage) {
    if (attachment.texture) return ImageOf(*attachment.texture,usage);
    if (attachment.renderbuffer) return ImageOf(*attachment.renderbuffer);
    return nullptr;
}

static void GLAD_API_PTR GenFramebuffers(GLsizei n,GLuint* names) { for (GLsizei i = 0; i < n; ++i) names[i] = framebuffers.add(); }
static void GLAD_API_PTR DeleteFramebuffers(GLsizei n,const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) if (Framebuffer* framebuffer = framebuffers.get(names[i])) {
        FlushClears();
        if (gl.draw == framebuffer) { gl.draw = WindowBuffer(); dirty |= DirtyTarget; }
        if (gl.read == framebuffer) gl.read = WindowBuffer();
        framebuffers.drop(names[i]);
    }
}
static GLboolean GLAD_API_PTR IsFramebuffer(GLuint name) { const Framebuffer* framebuffer = name ? framebuffers.get(name) : nullptr; return framebuffer && framebuffer->ever_bound ? GL_TRUE : GL_FALSE; }
static void GLAD_API_PTR BindFramebuffer(GLenum target,GLuint name) {
    Framebuffer* const framebuffer = name ? framebuffers.get(name) : WindowBuffer();
    if (!framebuffer) { RaiseError(GL_INVALID_OPERATION); return; }
    framebuffer->ever_bound = true;
    if (target != GL_READ_FRAMEBUFFER && gl.draw != framebuffer) { FeedCard(); gl.draw = framebuffer; dirty |= DirtyTarget; }
    if (target != GL_DRAW_FRAMEBUFFER) gl.read = framebuffer;
}
static Framebuffer* Target(GLenum target) { return target == GL_READ_FRAMEBUFFER ? gl.read : gl.draw; }
static void Attach(GLenum target,GLenum where,const Attachment& attachment) {
    Framebuffer* const framebuffer = Target(target);
    if (framebuffer == &window_buffer) { RaiseError(GL_INVALID_OPERATION); return; }
    // Clears that wait were asked for what was attached until now.
    FlushClears();
    if (attachment.texture) attachment.texture->wanted |= where >= GL_COLOR_ATTACHMENT0 && where < GL_COLOR_ATTACHMENT0+MaxColors ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (where >= GL_COLOR_ATTACHMENT0 && where < GL_COLOR_ATTACHMENT0+MaxColors) framebuffer->colors[where-GL_COLOR_ATTACHMENT0] = attachment;
    else if (where == GL_DEPTH_ATTACHMENT) framebuffer->depth = attachment;
    else if (where == GL_STENCIL_ATTACHMENT) framebuffer->stencil = attachment;
    else if (where == GL_DEPTH_STENCIL_ATTACHMENT) framebuffer->depth = framebuffer->stencil = attachment;
    else { Unsupported("attachment %x",where); return; }
    if (framebuffer == gl.draw) dirty |= DirtyTarget;
}
static void AttachTexture(GLenum target,GLenum where,GLuint name,GLint level,GLint layer,bool layered) {
    Attachment attachment; attachment.texture = name ? textures.get(name) : nullptr;
    if (name && !attachment.texture) { RaiseError(GL_INVALID_OPERATION); return; }
    attachment.level = level; attachment.layer = layer; attachment.layered = layered;
    Attach(target,where,attachment);
}
static void GLAD_API_PTR FramebufferTexture2D(GLenum target,GLenum where,GLenum,GLuint name,GLint level) { AttachTexture(target,where,name,level,0,false); }
static void GLAD_API_PTR FramebufferTexture(GLenum target,GLenum where,GLuint name,GLint level) {
    if (name) Unsupported("attaching all layers of a texture at once");
    AttachTexture(target,where,name,level,0,false);
}
static void GLAD_API_PTR FramebufferTextureLayer(GLenum target,GLenum where,GLuint name,GLint level,GLint layer) { AttachTexture(target,where,name,level,layer,false); }
static void GLAD_API_PTR FramebufferRenderbuffer(GLenum target,GLenum where,GLenum,GLuint name) {
    Attachment attachment; attachment.renderbuffer = name ? renderbuffers.get(name) : nullptr;
    Attach(target,where,attachment);
}
static GLenum GLAD_API_PTR CheckFramebufferStatus(GLenum target) {
    const Framebuffer* framebuffer = Target(target);
    if (framebuffer == &window_buffer) return GL_FRAMEBUFFER_COMPLETE;
    bool any = false; uint32_t samples = 0;
    const auto look = [&](const Attachment& attachment) -> GLenum {
        const FormatInfo* format = nullptr; uint32_t width = 0,its = 1;
        if (attachment.texture) { format = attachment.texture->format; its = attachment.texture->samples; if (!attachment.texture->levels.empty()) width = attachment.texture->levels[0].width; }
        else if (attachment.renderbuffer) { format = attachment.renderbuffer->format; width = attachment.renderbuffer->width; its = attachment.renderbuffer->samples; }
        else return 0;
        if (!format || !width) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        if (samples && samples != its) return GL_FRAMEBUFFER_INCOMPLETE_MULTISAMPLE;
        samples = its; any = true; return 0;
    };
    for (const auto& color : framebuffer->colors) if (const GLenum wrong = look(color)) return wrong;
    if (const GLenum wrong = look(framebuffer->depth)) return wrong;
    if (const GLenum wrong = look(framebuffer->stencil)) return wrong;
    return any ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
}
static void GLAD_API_PTR GetFramebufferAttachmentParameteriv(GLenum target,GLenum where,GLenum what,GLint* value) {
    const Framebuffer* framebuffer = Target(target);
    const Attachment none; const Attachment& attachment = where >= GL_COLOR_ATTACHMENT0 && where < GL_COLOR_ATTACHMENT0+MaxColors ? framebuffer->colors[where-GL_COLOR_ATTACHMENT0] :
        where == GL_DEPTH_ATTACHMENT || where == GL_DEPTH_STENCIL_ATTACHMENT ? framebuffer->depth : where == GL_STENCIL_ATTACHMENT ? framebuffer->stencil : none;
    if (what == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) *value = attachment.texture ? GL_TEXTURE : attachment.renderbuffer ? GL_RENDERBUFFER : GL_NONE;
    else if (what == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME) *value = attachment.texture ? GLint(attachment.texture->name) : attachment.renderbuffer ? GLint(attachment.renderbuffer->name) : 0;
    else { Unsupported("attachment parameter %x",what); *value = 0; }
}
static void GLAD_API_PTR DrawBuffers(GLsizei n,const GLenum* buffers_named) {
    bool same = true;
    for (GLsizei i = 0; i < GLsizei(MaxColors); ++i) same = same && gl.draw->draw_buffers[i] == (i < n ? buffers_named[i] : GLenum(GL_NONE));
    if (same) return;
    FlushClears();
    for (GLsizei i = 0; i < GLsizei(MaxColors); ++i) gl.draw->draw_buffers[i] = i < n ? buffers_named[i] : GLenum(GL_NONE);
    dirty |= DirtyTarget;
}
static void GLAD_API_PTR DrawBuffer(GLenum buffer) { DrawBuffers(1,&buffer); }
static void GLAD_API_PTR ReadBufferName(GLenum buffer) { gl.read->read_buffer = buffer; }

static void GLAD_API_PTR GenRenderbuffers(GLsizei n,GLuint* names) { for (GLsizei i = 0; i < n; ++i) names[i] = renderbuffers.add(); }
static void GLAD_API_PTR DeleteRenderbuffers(GLsizei n,const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) if (Renderbuffer* renderbuffer = renderbuffers.get(names[i])) {
        FlushClears(); if (InPass()) EndPass(); dirty |= DirtyTarget;
        for (auto& framebuffer : framebuffers.held) if (framebuffer) {
            for (auto& color : framebuffer->colors) if (color.renderbuffer == renderbuffer) color = Attachment();
            if (framebuffer->depth.renderbuffer == renderbuffer) framebuffer->depth = Attachment();
            if (framebuffer->stencil.renderbuffer == renderbuffer) framebuffer->stencil = Attachment();
        }
        if (gl.renderbuffer == renderbuffer) gl.renderbuffer = nullptr;
        ReleaseImage(renderbuffer->image); renderbuffers.drop(names[i]);
    }
}
static void GLAD_API_PTR BindRenderbuffer(GLenum,GLuint name) { gl.renderbuffer = name ? renderbuffers.get(name) : nullptr; }
static void GLAD_API_PTR RenderbufferStorageMultisample(GLenum,GLsizei samples,GLenum internal_format,GLsizei width,GLsizei height) {
    if (!gl.renderbuffer) { RaiseError(GL_INVALID_OPERATION); return; }
    const FormatInfo* format = FormatOf(internal_format); if (!format) { Unsupported("renderbuffer format %x",internal_format); return; }
    if (gl.renderbuffer->image) { FlushClears(); if (InPass()) EndPass(); ReleaseImage(gl.renderbuffer->image); }
    gl.renderbuffer->format = format; gl.renderbuffer->width = uint32_t(width); gl.renderbuffer->height = uint32_t(height); gl.renderbuffer->samples = uint32_t(SamplesFor(samples));
    dirty |= DirtyTarget;
}
static void GLAD_API_PTR RenderbufferStorage(GLenum target,GLenum internal_format,GLsizei width,GLsizei height) { RenderbufferStorageMultisample(target,0,internal_format,width,height); }

static void GLAD_API_PTR ReadPixels(GLint x,GLint y,GLsizei width,GLsizei height,GLenum format,GLenum type,void* into) {
    if (width <= 0 || height <= 0) return;
    const bool depth = format == GL_DEPTH_COMPONENT;
    const Attachment* attachment = nullptr;
    if (depth) attachment = &gl.read->depth;
    else if (gl.read == &window_buffer) attachment = &window_buffer.colors[0];
    else if (gl.read->read_buffer >= GL_COLOR_ATTACHMENT0 && gl.read->read_buffer < GL_COLOR_ATTACHMENT0+MaxColors) attachment = &gl.read->colors[gl.read->read_buffer-GL_COLOR_ATTACHMENT0];
    FlushClears();
    Image* const image = attachment ? ImageOf(*attachment,0) : nullptr;
    if (!image || image->samples != VK_SAMPLE_COUNT_1_BIT) { RaiseError(GL_INVALID_OPERATION); return; }
    if (image->layout == VK_IMAGE_LAYOUT_UNDEFINED) Use(image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
    // What lies outside the image is left as it was.
    const GLint left = std::max(0,x),bottom = std::max(0,y),right = std::min(GLint(image->width),x+width),top = std::min(GLint(image->height),y+height);
    if (right <= left || top <= bottom) return;
    if (left != x || bottom != y || right != x+width || top != y+height) {
        const GLint row = gl.pack_row,skip_rows = gl.pack_skip_rows,skip_pixels = gl.pack_skip_pixels;
        if (!gl.pack_row) gl.pack_row = width;
        gl.pack_skip_rows += bottom-y; gl.pack_skip_pixels += left-x;
        ReadPixels(left,bottom,right-left,top-bottom,format,type,into);
        gl.pack_row = row; gl.pack_skip_rows = skip_rows; gl.pack_skip_pixels = skip_pixels;
        return;
    }
    std::vector<uint8_t> texels;
    ReadImage(image,depth ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),uint32_t(attachment->level),image->type == VK_IMAGE_TYPE_3D ? 0 : uint32_t(attachment->layer),1,
        {x,y,image->type == VK_IMAGE_TYPE_3D ? attachment->layer : 0},{uint32_t(width),uint32_t(height),1},texels);
    StoreOut(*FormatOf(image->format),texels,format,type,into,uint32_t(width),uint32_t(height));
}

// ---- vertex arrays -----------------------------------------------------------------------------------------------------

static void GLAD_API_PTR GenVertexArrays(GLsizei n,GLuint* names) { for (GLsizei i = 0; i < n; ++i) names[i] = vertex_arrays.add(); }
static VertexArray no_array;
static void GLAD_API_PTR DeleteVertexArrays(GLsizei n,const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) if (VertexArray* array = vertex_arrays.get(names[i])) { if (gl.vertex_array == array) { gl.vertex_array = &no_array; dirty |= DirtyVertex; } vertex_arrays.drop(names[i]); }
}
static void GLAD_API_PTR BindVertexArray(GLuint name) {
    VertexArray* const array = name ? vertex_arrays.get(name) : &no_array;
    if (!array) { RaiseError(GL_INVALID_OPERATION); return; }
    if (gl.vertex_array != array) { gl.vertex_array = array; dirty |= DirtyVertex; }
}
static void GLAD_API_PTR EnableVertexAttribArray(GLuint index) {
    if (index >= MaxAttributes) { RaiseError(GL_INVALID_VALUE); return; }
    if (!gl.vertex_array->attributes[index].enabled) { gl.vertex_array->attributes[index].enabled = true; ++gl.vertex_array->version; dirty |= DirtyVertex; }
}
static void GLAD_API_PTR DisableVertexAttribArray(GLuint index) {
    if (index >= MaxAttributes) { RaiseError(GL_INVALID_VALUE); return; }
    if (gl.vertex_array->attributes[index].enabled) { gl.vertex_array->attributes[index].enabled = false; ++gl.vertex_array->version; dirty |= DirtyVertex; }
}
static void Point(GLuint index,GLint size,GLenum type,bool normalized,bool integer,GLsizei stride,const void* offset) {
    if (index >= MaxAttributes) { RaiseError(GL_INVALID_VALUE); return; }
    Attribute& attribute = gl.vertex_array->attributes[index]; const bool enabled = attribute.enabled;
    attribute = Attribute(); attribute.enabled = enabled; attribute.size = size; attribute.type = type; attribute.normalized = normalized; attribute.integer = integer;
    attribute.stride = stride ? stride : GLsizei(size*(type == GL_UNSIGNED_BYTE || type == GL_BYTE ? 1 : type == GL_UNSIGNED_SHORT || type == GL_SHORT || type == GL_HALF_FLOAT ? 2 : 4));
    attribute.offset = reinterpret_cast<GLsizeiptr>(offset); attribute.buffer = gl.array;
    ++gl.vertex_array->version; dirty |= DirtyVertex;
}
static void GLAD_API_PTR VertexAttribPointer(GLuint index,GLint size,GLenum type,GLboolean normalized,GLsizei stride,const void* offset) { Point(index,size,type,normalized != GL_FALSE,false,stride,offset); }
static void GLAD_API_PTR VertexAttribIPointer(GLuint index,GLint size,GLenum type,GLsizei stride,const void* offset) { Point(index,size,type,false,true,stride,offset); }

// ---- queries and fences ------------------------------------------------------------------------------------------------

constexpr uint32_t PoolSlots = 256;
struct QuerySlot { VkQueryPool pool; uint32_t slot; };
static std::vector<QuerySlot> free_slots[2]; static std::vector<std::pair<Query::Part,int>> spent_slots; static std::vector<VkQueryPool> pools;

static void Spend(Query& query) {
    for (const auto& part : query.parts) spent_slots.push_back({part,query.target == GL_SAMPLES_PASSED ? 1 : 0});
    query.parts.clear();
}
static Query::Part TakeSlot(int kind) {
    auto& free = free_slots[kind];
    if (free.empty()) {
        size_t kept = 0;
        for (auto& spent : spent_slots) {
            if (spent.first.serial <= dev.finished) { vkResetQueryPool(dev.device,spent.first.pool,spent.first.slot,1); free_slots[spent.second].push_back({spent.first.pool,spent.first.slot}); }
            else spent_slots[kept++] = spent;
        }
        spent_slots.resize(kept);
    }
    if (free.empty()) {
        VkQueryPoolCreateInfo info = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; info.queryType = kind ? VK_QUERY_TYPE_OCCLUSION : VK_QUERY_TYPE_TIMESTAMP; info.queryCount = PoolSlots;
        VkQueryPool pool; Check(vkCreateQueryPool(dev.device,&info,nullptr,&pool),"making a query pool");
        vkResetQueryPool(dev.device,pool,0,PoolSlots); pools.push_back(pool);
        for (uint32_t i = PoolSlots; i-- > 0;) free.push_back({pool,i});
    }
    const QuerySlot slot = free.back(); free.pop_back();
    return {slot.pool,slot.slot,CurrentSerial()};
}
static Query* counting = nullptr; static bool counting_in_pass = false;

static void Moment(Query& query) {
    const Query::Part part = TakeSlot(0);
    vkCmdWriteTimestamp2(MainInPass(),VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,part.pool,part.slot);
    query.parts.push_back(part);
}
static void GLAD_API_PTR GenQueries(GLsizei n,GLuint* names) { for (GLsizei i = 0; i < n; ++i) names[i] = queries.add(); }
static void GLAD_API_PTR DeleteQueries(GLsizei n,const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) if (Query* query = queries.get(names[i])) { if (counting == query) { if (counting_in_pass) EndQueriesInPass(); counting = nullptr; } Spend(*query); queries.drop(names[i]); }
}
static GLboolean GLAD_API_PTR IsQuery(GLuint name) { return name && queries.get(name) ? GL_TRUE : GL_FALSE; }
static void Restart(Query& query,GLenum target) { Spend(query); query.target = target; query.read = false; query.result = 0; }

void BeginQueriesInPass() {
    if (!counting || counting_in_pass) return;
    const Query::Part part = TakeSlot(1); counting->parts.push_back(part); counting_in_pass = true;
    vkCmdBeginQuery(MainInPass(),part.pool,part.slot,VK_QUERY_CONTROL_PRECISE_BIT);
}
void EndQueriesInPass() {
    if (!counting || !counting_in_pass) return;
    vkCmdEndQuery(MainInPass(),counting->parts.back().pool,counting->parts.back().slot); counting_in_pass = false;
}
static void GLAD_API_PTR BeginQuery(GLenum target,GLuint name) {
    Query* query = queries.get(name); if (!query) { RaiseError(GL_INVALID_OPERATION); return; }
    if (target == GL_ANY_SAMPLES_PASSED || target == GL_ANY_SAMPLES_PASSED_CONSERVATIVE) target = GL_SAMPLES_PASSED;
    Restart(*query,target); query->active = true;
    if (target == GL_TIME_ELAPSED) Moment(*query);
    else if (target == GL_SAMPLES_PASSED) { counting = query; if (InPass()) BeginQueriesInPass(); }
    else Unsupported("query %x",target);
}
static void GLAD_API_PTR EndQuery(GLenum target) {
    if (target == GL_ANY_SAMPLES_PASSED || target == GL_ANY_SAMPLES_PASSED_CONSERVATIVE) target = GL_SAMPLES_PASSED;
    Query* active = nullptr;
    if (target == GL_SAMPLES_PASSED) { active = counting; if (counting_in_pass) EndQueriesInPass(); counting = nullptr; }
    else for (auto& query : queries.held) if (query && query->active && query->target == target) { active = query.get(); break; }
    if (!active) { RaiseError(GL_INVALID_OPERATION); return; }
    if (target == GL_TIME_ELAPSED) Moment(*active);
    active->active = false;
}
static void GLAD_API_PTR QueryCounter(GLuint name,GLenum target) {
    Query* query = queries.get(name); if (!query) { RaiseError(GL_INVALID_OPERATION); return; }
    Restart(*query,target); Moment(*query);
}
static bool Finished(const Query& query) { for (const auto& part : query.parts) if (part.serial > dev.finished) return false; return true; }
static uint64_t ResultOf(Query& query) {
    if (query.read) return query.result;
    uint64_t last = 0; for (const auto& part : query.parts) last = std::max(last,part.serial);
    if (last > dev.submitted) Submit();
    WaitFor(last);
    std::vector<uint64_t> values;
    for (const auto& part : query.parts) {
        uint64_t value = 0;
        // The work is done, so it is there, or as good as. A card that has gone never tells it: that is found out, not waited for.
        const ULONGLONG from = GetTickCount64();
        while (!dev.lost && vkGetQueryPoolResults(dev.device,part.pool,part.slot,1,8,&value,8,VK_QUERY_RESULT_64_BIT) == VK_NOT_READY) {
            Poll(); if (GetTickCount64()-from > 2000) { Log("ERROR a query was never answered"); value = 0; break; }
            Sleep(0);
        }
        if (query.target != GL_SAMPLES_PASSED && dev.timestamp_bits < 64) value &= (1ull<<dev.timestamp_bits)-1;
        values.push_back(value);
    }
    const double period = dev.properties.limits.timestampPeriod;
    query.result = 0;
    if (query.target == GL_SAMPLES_PASSED) for (uint64_t value : values) query.result += value;
    else if (query.target == GL_TIME_ELAPSED) query.result = values.size() == 2 && values[1] > values[0] ? uint64_t(double(values[1]-values[0])*period) : 0;
    else query.result = values.empty() ? 0 : uint64_t(double(values[0])*period);
    query.read = true; Spend(query);
    return query.result;
}
static uint64_t AskQuery(GLuint name,GLenum what) {
    Query* query = queries.get(name); if (!query) { RaiseError(GL_INVALID_OPERATION); return 0; }
    if (what == GL_QUERY_RESULT_AVAILABLE) {
        if (query->read || Finished(*query)) return 1;
        Poll();
        // Asked again and again for work that has not been handed over: hand it over, or the asking would never end.
        static uint64_t serial = 0; static int times = 0;
        if (serial != CurrentSerial()) { serial = CurrentSerial(); times = 0; }
        if (++times > 4096) Submit();
        return Finished(*query) ? 1 : 0;
    }
    if (what == GL_QUERY_RESULT_NO_WAIT && !query->read && !Finished(*query)) return 0;
    return ResultOf(*query);
}
static void GLAD_API_PTR GetQueryObjectiv(GLuint name,GLenum what,GLint* value) { *value = GLint(std::min<uint64_t>(AskQuery(name,what),0x7fffffffull)); }
static void GLAD_API_PTR GetQueryObjectuiv(GLuint name,GLenum what,GLuint* value) { *value = GLuint(std::min<uint64_t>(AskQuery(name,what),0xffffffffull)); }
static void GLAD_API_PTR GetQueryObjectui64v(GLuint name,GLenum what,GLuint64* value) { *value = AskQuery(name,what); }

// Only the time is asked for as a long whole number: the card's clock, now.
static void GLAD_API_PTR GetInteger64v(GLenum what,GLint64* value) {
    *value = 0;
    if (what != GL_TIMESTAMP || !dev.features.clocks) return;
    VkCalibratedTimestampInfoKHR ask = {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR}; ask.timeDomain = VK_TIME_DOMAIN_DEVICE_KHR;
    uint64_t now = 0,within = 0; if (vkGetCalibratedTimestampsEXT(dev.device,1,&ask,&now,&within) != VK_SUCCESS) return;
    if (dev.timestamp_bits < 64) now &= (1ull<<dev.timestamp_bits)-1;
    *value = GLint64(double(now)*dev.properties.limits.timestampPeriod);
}

static GLsync GLAD_API_PTR FenceSync(GLenum,GLbitfield) { return reinterpret_cast<GLsync>(new Sync{CurrentSerial()}); }
static void GLAD_API_PTR DeleteSync(GLsync sync) { delete reinterpret_cast<Sync*>(sync); }
static GLenum GLAD_API_PTR ClientWaitSync(GLsync handle,GLbitfield,GLuint64 timeout) {
    const Sync* sync = reinterpret_cast<const Sync*>(handle); if (!sync) return GL_WAIT_FAILED;
    if (sync->serial <= dev.finished) return GL_ALREADY_SIGNALED;
    if (sync->serial > dev.submitted) Submit();
    // Nothing was recorded since the last work handed over: that is what the fence stands behind.
    const uint64_t serial = std::min(sync->serial,dev.submitted);
    if (serial <= dev.finished) return GL_ALREADY_SIGNALED;
    // The renderer waits for the last frame with this one drawn and not yet shown. The card is given it first, to go straight on with.
    if (timeout) HandOverEarly();
    return WaitFor(serial,timeout) ? GL_CONDITION_SATISFIED : GL_TIMEOUT_EXPIRED;
}

// ---- starting and stopping ---------------------------------------------------------------------------------------------

void InitObjects() { gl.vertex_array = &no_array; window_buffer.draw_buffers[0] = window_buffer.read_buffer = GL_BACK; gl.draw = gl.read = WindowBuffer(); }

void CloseObjects() {
    for (auto& texture : textures.held) if (texture) ReleaseImage(texture->image);
    for (auto& renderbuffer : renderbuffers.held) if (renderbuffer) ReleaseImage(renderbuffer->image);
    for (auto& buffer : buffers.held) if (buffer) ReleaseBacking(buffer->backing);
    ReleaseImage(window_color.image); ReleaseImage(window_depth.image);
    window_buffer = Framebuffer(); window_color = window_depth = Renderbuffer(); no_array = VertexArray();
    textures = Names<Texture>(); renderbuffers = Names<Renderbuffer>(); buffers = Names<Buffer>(); framebuffers = Names<Framebuffer>(); vertex_arrays = Names<VertexArray>(); samplers = Names<SamplerObject>(); queries = Names<Query>();
    for (const auto& one : made_samplers) vkDestroySampler(dev.device,one.sampler,nullptr);
    made_samplers.clear();
    for (VkQueryPool pool : pools) vkDestroyQueryPool(dev.device,pool,nullptr);
    pools.clear(); free_slots[0].clear(); free_slots[1].clear(); spent_slots.clear(); counting = nullptr; counting_in_pass = false;
    gl = State();
}

#define ENTRY(name) {"gl" #name,reinterpret_cast<GLADapiproc>(name)}
extern const struct ObjectEntry { const char* name; GLADapiproc call; } object_entries[] = {
    ENTRY(GenBuffers),ENTRY(DeleteBuffers),ENTRY(BindBuffer),ENTRY(BindBufferRange),ENTRY(BindBufferBase),ENTRY(BufferData),ENTRY(BufferSubData),ENTRY(BufferStorage),ENTRY(GetBufferSubData),
    ENTRY(MapBufferRange),ENTRY(UnmapBuffer),ENTRY(ClearBufferData),ENTRY(IsBuffer),
    ENTRY(GenTextures),ENTRY(DeleteTextures),ENTRY(IsTexture),ENTRY(ActiveTexture),ENTRY(BindTexture),ENTRY(TexImage2D),ENTRY(TexImage3D),ENTRY(TexImage2DMultisample),ENTRY(TexSubImage2D),ENTRY(TexSubImage3D),
    ENTRY(GenerateMipmap),ENTRY(TexParameterf),ENTRY(TexParameteri),ENTRY(GenSamplers),ENTRY(DeleteSamplers),ENTRY(BindSampler),ENTRY(SamplerParameterf),ENTRY(SamplerParameteri),ENTRY(TexBuffer),ENTRY(GetTexImage),ENTRY(BindImageTexture),
    ENTRY(GenFramebuffers),ENTRY(DeleteFramebuffers),ENTRY(IsFramebuffer),ENTRY(BindFramebuffer),ENTRY(FramebufferTexture2D),ENTRY(FramebufferTexture),ENTRY(FramebufferTextureLayer),ENTRY(FramebufferRenderbuffer),
    ENTRY(CheckFramebufferStatus),ENTRY(GetFramebufferAttachmentParameteriv),ENTRY(DrawBuffers),ENTRY(DrawBuffer),{"glReadBuffer",reinterpret_cast<GLADapiproc>(ReadBufferName)},
    ENTRY(GenRenderbuffers),ENTRY(DeleteRenderbuffers),ENTRY(BindRenderbuffer),ENTRY(RenderbufferStorage),ENTRY(RenderbufferStorageMultisample),ENTRY(ReadPixels),
    ENTRY(GenVertexArrays),ENTRY(DeleteVertexArrays),ENTRY(BindVertexArray),ENTRY(EnableVertexAttribArray),ENTRY(DisableVertexAttribArray),ENTRY(VertexAttribPointer),ENTRY(VertexAttribIPointer),
    ENTRY(GenQueries),ENTRY(DeleteQueries),ENTRY(IsQuery),ENTRY(BeginQuery),ENTRY(EndQuery),ENTRY(QueryCounter),ENTRY(GetQueryObjectiv),ENTRY(GetQueryObjectuiv),ENTRY(GetQueryObjectui64v),
    ENTRY(GetInteger64v),ENTRY(FenceSync),ENTRY(DeleteSync),ENTRY(ClientWaitSync),
};
extern const size_t object_entry_count = sizeof(object_entries)/sizeof(object_entries[0]);

}
