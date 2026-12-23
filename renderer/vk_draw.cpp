/*
* Descent 3MASTERED
*
* The Vulkan device: state, passes, pipelines, descriptor sets, draws, copies between framebuffers, and the table of calls.
* See vk_local.h.
*/
#include "vk_local.h"
#include "args.h"
#include "gameloop.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <set>

namespace vkd {

State gl;
Moments moments;
uint32_t dirty = DirtyAll;
static GLenum error = GL_NO_ERROR;
void RaiseError(GLenum raised) { if (error == GL_NO_ERROR) error = raised; }

constexpr VkPipelineStageFlags2 DepthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
constexpr VkPipelineStageFlags2 ReadingStages = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;

// ---- what is drawn into ------------------------------------------------------------------------------------------------

struct Target {
    uint32_t count = 0,width = 0,height = 0; VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    int levels[MaxColors+1] = {},layers[MaxColors+1] = {}; Image* colors[MaxColors] = {}; ViewRef views[MaxColors]; Image* depth = nullptr; ViewRef depth_view; bool stencil = false;
    bool same(const Target& other) const {
        if (count != other.count || width != other.width || height != other.height || depth_view.id != other.depth_view.id || stencil != other.stencil) return false;
        for (uint32_t i = 0; i < count; ++i) if (views[i].id != other.views[i].id) return false;
        return true;
    }
    bool any() const { if (depth) return true; for (uint32_t i = 0; i < count; ++i) if (colors[i]) return true; return false; }
};
static Target target;
static bool pass_open = false,depth_read_only = false;
struct Clears { uint32_t colors = 0; VkClearColorValue values[MaxColors]; bool depth = false,stencil = false; float depth_value = 1; uint32_t stencil_value = 0; bool any() const { return colors || depth || stencil; } };
static Clears clears;

struct Bound {                                    // what the command buffer has been told
    VkPipeline pipeline = VK_NULL_HANDLE; VkPipelineLayout layout = VK_NULL_HANDLE; VkDescriptorSet sets[SetCount] = {}; uint32_t offsets[MaxDynamicUniforms] = {}; uint32_t offset_count = 0;
    VkBuffer vertices[MaxAttributes] = {}; VkDeviceSize vertex_offsets[MaxAttributes] = {}; VkBuffer elements = VK_NULL_HANDLE; VkIndexType element_type = VK_INDEX_TYPE_UINT32;
    int topology = -1;
};
static Bound bound;
static uint64_t pass_draws = 0;
void ForgetPass() { bound = Bound(); pass_open = false; dirty = DirtyAll; }
bool InPass() { return pass_open; }

void EndPass() {
    if (!pass_open) return;
    EndQueriesInPass();
    if (Stamping()) StampPass(false);
    vkCmdEndRendering(MainInPass());
    pass_open = false;
    if (Stamping()) {
        std::string formats; for (uint32_t i = 0; i < target.count; ++i) formats += target.colors[i] ? " "+std::to_string(int(target.colors[i]->format))+(target.colors[i]->usage & VK_IMAGE_USAGE_STORAGE_BIT ? "s" : "") : std::string(" -");
        Stamp("PASS %ux%u x%u colours%s depth %d draws %u last program %u",target.width,target.height,unsigned(target.samples),formats.c_str(),target.depth ? int(target.depth->format) : 0,unsigned(counts.draws-pass_draws),gl.program ? gl.program->name : 0);
    }
}

static VkImageLayout ReadOnlyDepth(const Image* image) {
    return image->aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
}

static void OpenPass() {
    if (pass_open) return;
    VkRenderingAttachmentInfo colors[MaxColors],depth = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO},stencil = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    for (uint32_t i = 0; i < target.count; ++i) {
        colors[i] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}; Image* const image = target.colors[i]; if (!image) continue;
        const bool cleared = (clears.colors>>i & 1u) != 0,empty = image->layout == VK_IMAGE_LAYOUT_UNDEFINED;
        UseTarget(image,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,target.levels[i],target.layers[i]);
        colors[i].imageView = target.views[i].view; colors[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colors[i].loadOp = cleared ? VK_ATTACHMENT_LOAD_OP_CLEAR : empty ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD; colors[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (cleared) colors[i].clearValue.color = clears.values[i];
    }
    if (target.depth) {
        const bool empty = target.depth->layout == VK_IMAGE_LAYOUT_UNDEFINED;
        if ((clears.depth || clears.stencil) && depth_read_only) depth_read_only = false;
        const VkImageLayout layout = depth_read_only ? ReadOnlyDepth(target.depth) : target.depth->aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        if (depth_read_only) Use(target.depth,layout,DepthStages|ReadingStages,VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_2_SHADER_SAMPLED_READ_BIT|
            (target.stencil ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0));
        else UseTarget(target.depth,layout,DepthStages,VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,target.levels[MaxColors],target.layers[MaxColors]);
        depth.imageView = target.depth_view.view; depth.imageLayout = layout; depth.storeOp = depth_read_only ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        depth.loadOp = clears.depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : empty ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD; depth.clearValue.depthStencil.depth = clears.depth_value;
        stencil = depth; stencil.storeOp = VK_ATTACHMENT_STORE_OP_STORE; stencil.loadOp = clears.stencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : empty ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD; stencil.clearValue.depthStencil.stencil = clears.stencil_value;
    }
    FlushBarriers();
    VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO}; info.renderArea.extent = {target.width,target.height}; info.layerCount = 1;
    info.colorAttachmentCount = target.count; info.pColorAttachments = colors;
    if (target.depth) { info.pDepthAttachment = &depth; if (target.depth->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) info.pStencilAttachment = &stencil; }
    vkCmdBeginRendering(MainInPass(),&info);
    pass_open = true; ++counts.passes; clears = Clears(); pass_draws = counts.draws; if (Stamping()) StampPass(true);
    BeginQueriesInPass();
}

void FlushClears() { if (clears.any()) { OpenPass(); EndPass(); } }

// Finds what the bound framebuffer draws into now. A pass that is open goes on if that has not changed.
static bool ResolveTarget() {
    if (!(dirty & DirtyTarget)) return target.any();
    Target now; const Framebuffer& framebuffer = *gl.draw; const bool window = gl.draw == WindowBuffer();
    now.width = now.height = ~0u;
    const auto fit = [&now](const Image* image,int level) { now.width = std::min(now.width,std::max(1u,image->width>>level)); now.height = std::min(now.height,std::max(1u,image->height>>level)); now.samples = image->samples; };
    for (uint32_t i = 0; i < MaxColors; ++i) {
        const GLenum named = framebuffer.draw_buffers[i]; if (named == GL_NONE) continue;
        const uint32_t from = window ? 0 : named-GL_COLOR_ATTACHMENT0; if (from >= MaxColors) { Unsupported("draw buffer %x",named); continue; }
        const Attachment& attachment = framebuffer.colors[from]; Image* const image = ImageOf(attachment,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT); if (!image) continue;
        now.colors[i] = image; now.levels[i] = attachment.level; now.layers[i] = attachment.layer; now.count = i+1; fit(image,attachment.level);
        now.views[i] = ViewOf(image,VK_IMAGE_VIEW_TYPE_2D,VK_IMAGE_ASPECT_COLOR_BIT,uint32_t(attachment.level),1,uint32_t(attachment.layer),1);
    }
    if (Image* const image = ImageOf(framebuffer.depth,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
        now.depth = image; now.levels[MaxColors] = framebuffer.depth.level; now.layers[MaxColors] = framebuffer.depth.layer; fit(image,framebuffer.depth.level); now.depth_view = ViewOf(image,VK_IMAGE_VIEW_TYPE_2D,image->aspects,uint32_t(framebuffer.depth.level),1,uint32_t(framebuffer.depth.layer),1);
        now.stencil = (image->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) && (window || framebuffer.stencil.texture || framebuffer.stencil.renderbuffer);
    }
    dirty &= ~uint32_t(DirtyTarget);
    if (!now.same(target)) {
        FlushClears(); EndPass();
        const auto mark = [](bool held) { for (uint32_t i = 0; i < target.count; ++i) if (target.colors[i]) target.colors[i]->targeted = held; if (target.depth) target.depth->targeted = held; };
        mark(false); target = now; mark(true); LayoutsMoved(); depth_read_only = false; dirty |= DirtyPipeline|DirtyViewport|DirtyScissor|DirtyDepth;
    }
    return target.any();
}

void ImageGoing(const Image* image) {
    bool named = target.depth == image; for (uint32_t i = 0; i < target.count; ++i) named = named || target.colors[i] == image;
    if (!named) return;
    FlushClears(); EndPass();
    for (uint32_t i = 0; i < target.count; ++i) if (target.colors[i]) target.colors[i]->targeted = false;
    if (target.depth) target.depth->targeted = false;
    target = Target(); dirty |= DirtyTarget;
}

// ---- clearing ----------------------------------------------------------------------------------------------------------

static VkRect2D DrawArea() {
    VkRect2D area = {{0,0},{target.width,target.height}};
    if (gl.scissor_test) {
        const int64_t left = std::max<int64_t>(0,gl.scissor[0]),bottom = std::max<int64_t>(0,gl.scissor[1]),right = std::min<int64_t>(target.width,int64_t(gl.scissor[0])+gl.scissor[2]),top = std::min<int64_t>(target.height,int64_t(gl.scissor[1])+gl.scissor[3]);
        area.offset = {int32_t(std::min<int64_t>(left,target.width)),int32_t(std::min<int64_t>(bottom,target.height))};
        area.extent = {uint32_t(std::max<int64_t>(0,right-left)),uint32_t(std::max<int64_t>(0,top-bottom))};
    }
    return area;
}
static void ClearQuad(uint32_t color,const VkClearColorValue& value,uint32_t mask,const VkRect2D& area);

static void ClearNow(uint32_t colors,const VkClearColorValue* values,bool depth,float depth_value,bool stencil,uint32_t stencil_value) {
    if (!ResolveTarget()) return;
    const VkRect2D area = DrawArea(); if (!area.extent.width || !area.extent.height) return;
    const bool whole = area.extent.width == target.width && area.extent.height == target.height;
    depth = depth && target.depth && gl.depth_mask; stencil = stencil && target.depth && target.stencil && (gl.stencil_write & 0xffu);
    for (uint32_t i = 0; i < MaxColors; ++i) {
        const GLboolean* mask = gl.masks[i]; const uint32_t kept = uint32_t((mask[0] ? 1 : 0)|(mask[1] ? 2 : 0)|(mask[2] ? 4 : 0)|(mask[3] ? 8 : 0));
        if (!(colors>>i & 1u)) continue;
        if (i >= target.count || !target.colors[i] || !kept) { colors &= ~(1u<<i); continue; }
        const uint32_t channels = (1u<<FormatOf(target.colors[i]->format)->channels)-1;
        if ((kept & channels) != channels) { ClearQuad(i,values[i],kept,area); colors &= ~(1u<<i); }
    }
    if (!colors && !depth && !stencil) return;
    if (whole && !pass_open) {
        for (uint32_t i = 0; i < MaxColors; ++i) if (colors>>i & 1u) clears.values[i] = values[i];
        clears.colors |= colors;
        if (depth) { clears.depth = true; clears.depth_value = depth_value; }
        if (stencil) { clears.stencil = true; clears.stencil_value = stencil_value; }
        return;
    }
    if ((depth || stencil) && depth_read_only) { EndPass(); depth_read_only = false; }
    OpenPass();
    VkClearAttachment parts[MaxColors+1]; uint32_t count = 0;
    for (uint32_t i = 0; i < target.count; ++i) if (colors>>i & 1u) { parts[count] = {VK_IMAGE_ASPECT_COLOR_BIT,i,{}}; parts[count++].clearValue.color = values[i]; }
    if (depth || stencil) { parts[count] = {VkImageAspectFlags((depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0)|(stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)),0,{}}; parts[count++].clearValue.depthStencil = {depth_value,stencil_value}; }
    const VkClearRect rect = {area,0,1}; vkCmdClearAttachments(MainInPass(),count,parts,1,&rect);
}
static void GLAD_API_PTR Clear(GLbitfield mask) {
    VkClearColorValue values[MaxColors]; for (auto& value : values) std::memcpy(value.float32,gl.clear_color,16);
    ClearNow(mask & GL_COLOR_BUFFER_BIT ? ~0u : 0u,values,(mask & GL_DEPTH_BUFFER_BIT) != 0,float(std::max(0.,std::min(gl.clear_depth,1.))),(mask & GL_STENCIL_BUFFER_BIT) != 0,uint32_t(gl.clear_stencil) & 255u);
}
static void ClearOne(GLenum what,GLint index,const void* value) {
    VkClearColorValue values[MaxColors] = {};
    if (what == GL_COLOR && index >= 0 && index < GLint(MaxColors)) { std::memcpy(&values[index],value,16); ClearNow(1u<<index,values,false,0,false,0); }
    else if (what == GL_DEPTH) { float depth; std::memcpy(&depth,value,4); ClearNow(0,values,true,depth,false,0); }
    else if (what == GL_STENCIL) { uint32_t stencil; std::memcpy(&stencil,value,4); ClearNow(0,values,false,0,true,stencil & 255u); }
    else RaiseError(GL_INVALID_ENUM);
}
static void GLAD_API_PTR ClearBufferfv(GLenum what,GLint index,const GLfloat* value) { ClearOne(what,index,value); }
static void GLAD_API_PTR ClearBufferiv(GLenum what,GLint index,const GLint* value) { ClearOne(what,index,value); }
static void GLAD_API_PTR ClearBufferuiv(GLenum what,GLint index,const GLuint* value) { ClearOne(what,index,value); }

// ---- pipelines ---------------------------------------------------------------------------------------------------------

struct PipelineKey {
    uint32_t formats[MaxColors],depth_format,stencil_format;
    uint8_t samples,sample_shading,kind,lines_only,clip,color_count,attribute_count,binding_count;
    float point_size;
    struct { uint8_t enabled,source,target,equation,source_alpha,target_alpha,equation_alpha,mask; } blends[MaxColors];
    struct { uint8_t location,binding; uint16_t offset; uint32_t format; } attributes[MaxAttributes];
    uint32_t strides[MaxAttributes];
    uint32_t fixed;               // the switches that are settled: SwitchesOf
};

VkCompareOp CompareOf(GLenum func) {
    switch (func) { case GL_NEVER: return VK_COMPARE_OP_NEVER; case GL_LESS: return VK_COMPARE_OP_LESS; case GL_EQUAL: return VK_COMPARE_OP_EQUAL; case GL_LEQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case GL_GREATER: return VK_COMPARE_OP_GREATER; case GL_NOTEQUAL: return VK_COMPARE_OP_NOT_EQUAL; case GL_GEQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL; default: return VK_COMPARE_OP_ALWAYS; }
}
static VkBlendFactor FactorOf(GLenum factor) {
    switch (factor) { case GL_ZERO: return VK_BLEND_FACTOR_ZERO; case GL_ONE: return VK_BLEND_FACTOR_ONE; case GL_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR; case GL_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case GL_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR; case GL_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR; case GL_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA; case GL_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case GL_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA; case GL_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA; case GL_CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_COLOR; case GL_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case GL_CONSTANT_ALPHA: return VK_BLEND_FACTOR_CONSTANT_ALPHA; case GL_ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA; case GL_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    default: Unsupported("blend factor %x",factor); return VK_BLEND_FACTOR_ONE; }
}
static VkBlendOp BlendOf(GLenum equation) {
    switch (equation) { case GL_FUNC_ADD: return VK_BLEND_OP_ADD; case GL_FUNC_SUBTRACT: return VK_BLEND_OP_SUBTRACT; case GL_FUNC_REVERSE_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT; case GL_MIN: return VK_BLEND_OP_MIN; case GL_MAX: return VK_BLEND_OP_MAX;
    default: Unsupported("blend equation %x",equation); return VK_BLEND_OP_ADD; }
}
static VkFormat AttributeFormat(const Attribute& attribute) {
    const int n = attribute.size-1; if (n < 0 || n > 3) return VK_FORMAT_UNDEFINED;
    static const VkFormat floats[4] = {VK_FORMAT_R32_SFLOAT,VK_FORMAT_R32G32_SFLOAT,VK_FORMAT_R32G32B32_SFLOAT,VK_FORMAT_R32G32B32A32_SFLOAT},ints[4] = {VK_FORMAT_R32_SINT,VK_FORMAT_R32G32_SINT,VK_FORMAT_R32G32B32_SINT,VK_FORMAT_R32G32B32A32_SINT},
        uints[4] = {VK_FORMAT_R32_UINT,VK_FORMAT_R32G32_UINT,VK_FORMAT_R32G32B32_UINT,VK_FORMAT_R32G32B32A32_UINT};
    if (attribute.type == GL_FLOAT) return floats[n];
    if (attribute.integer && attribute.type == GL_INT) return ints[n];
    if (attribute.integer && attribute.type == GL_UNSIGNED_INT) return uints[n];
    if (attribute.type == GL_UNSIGNED_BYTE && attribute.normalized && n == 3) return VK_FORMAT_R8G8B8A8_UNORM;
    Unsupported("vertex attribute of %d components of type %x",attribute.size,attribute.type);
    return VK_FORMAT_UNDEFINED;
}

struct PipelineParts { VkShaderModule vertex,fragment,compute; VkPipelineLayout layout; GLuint program; const Program* whole; std::shared_ptr<Variant> variant; };

static void TellShader(VkPipeline pipeline,GLuint program,int samples) {   // -vulkan-shader-info: what the driver made of it
    for (VkShaderStageFlagBits stage : {VK_SHADER_STAGE_FRAGMENT_BIT,VK_SHADER_STAGE_COMPUTE_BIT}) {
        VkShaderStatisticsInfoAMD info = {}; size_t bytes = sizeof(info);
        if (vkGetShaderInfoAMD(dev.device,pipeline,stage,VK_SHADER_INFO_TYPE_STATISTICS_AMD,&bytes,&info) != VK_SUCCESS) continue;
        Log("program %u x%d stage %x: vector registers %u scalar %u, scratch %u",program,samples,stage,info.resourceUsage.numUsedVgprs,info.resourceUsage.numUsedSgprs,unsigned(info.resourceUsage.scratchMemUsageInBytes));
        static const int wanted = atoi(GameArgs[FindArg("-vulkan-shader-info")+1]);
        if (int(program) != wanted) continue;
        vkGetShaderInfoAMD(dev.device,pipeline,stage,VK_SHADER_INFO_TYPE_DISASSEMBLY_AMD,&bytes,nullptr); std::vector<char> text(bytes);
        vkGetShaderInfoAMD(dev.device,pipeline,stage,VK_SHADER_INFO_TYPE_DISASSEMBLY_AMD,&bytes,text.data());
        if (FILE* file = std::fopen(("shader-"+std::to_string(program)+".txt").c_str(),"wb")) { std::fwrite(text.data(),1,bytes,file); std::fclose(file); }
    }
}

enum Piece { Whole,VertexInput,BeforeRaster,Shading,Output };   // a pipeline, or one of the four parts it can be put together from
constexpr VkGraphicsPipelineLibraryFlagsEXT PieceFlags[] = {0,VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT,VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT,VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT,VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT};

static VkPipeline MakePipeline(const PipelineParts& given,const PipelineKey& key,Piece piece = Whole) {
    VkPipeline pipeline = VK_NULL_HANDLE; PipelineParts parts = given;
    if (parts.variant) {
        std::call_once(parts.variant->once,[&parts] { MakeVariant(*parts.whole,*parts.variant); });
        parts.fragment = parts.variant->module; if (!parts.fragment) return pipeline;
    }
    if (parts.compute) {
        VkComputePipelineCreateInfo info = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; info.layout = parts.layout;
        info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}; info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; info.stage.module = parts.compute; info.stage.pName = "main";
        const VkResult result = vkCreateComputePipelines(dev.device,DriverCache(),1,&info,nullptr,&pipeline);
        if (result < 0) Log("ERROR a compute pipeline could not be made (%d)",int(result));
        return pipeline;
    }
    const VkSpecializationMapEntry entries[2] = {{0,0,4},{1,4,4}}; struct { int32_t clip; float point; } values = {key.clip,key.point_size};
    const VkSpecializationInfo constants = {2,entries,sizeof(values),&values};
    VkPipelineShaderStageCreateInfo stages[2];
    for (int s = 0; s < 2; ++s) { stages[s] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}; stages[s].stage = s ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT; stages[s].module = s ? parts.fragment : parts.vertex; stages[s].pName = "main"; }
    stages[0].pSpecializationInfo = &constants;
    VkVertexInputAttributeDescription attributes[MaxAttributes]; VkVertexInputBindingDescription bindings[MaxAttributes];
    for (int a = 0; a < key.attribute_count; ++a) attributes[a] = {key.attributes[a].location,key.attributes[a].binding,VkFormat(key.attributes[a].format),key.attributes[a].offset};
    for (int b = 0; b < key.binding_count; ++b) bindings[b] = {uint32_t(b),key.strides[b],VK_VERTEX_INPUT_RATE_VERTEX};
    VkPipelineVertexInputStateCreateInfo vertex = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertex.vertexAttributeDescriptionCount = key.attribute_count; vertex.pVertexAttributeDescriptions = attributes; vertex.vertexBindingDescriptionCount = key.binding_count; vertex.pVertexBindingDescriptions = bindings;
    VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = key.kind == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : key.kind == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineViewportDepthClipControlCreateInfoEXT clip = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT}; clip.negativeOneToOne = VK_TRUE;
    if (dev.features.depth_clip_control) viewport.pNext = &clip;
    VkPipelineRasterizationStateCreateInfo raster = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = key.lines_only ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL; raster.cullMode = VK_CULL_MODE_NONE; raster.frontFace = VK_FRONT_FACE_CLOCKWISE; raster.lineWidth = 1;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT}; provoking.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
    VkPipelineRasterizationLineStateCreateInfoEXT line = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT}; line.lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_BRESENHAM_EXT;
    if (dev.features.provoking_vertex) { provoking.pNext = raster.pNext; raster.pNext = &provoking; }
    if (dev.features.bresenham && (key.kind == 1 || key.lines_only) && key.samples == 1) { line.pNext = raster.pNext; raster.pNext = &line; }
    VkPipelineMultisampleStateCreateInfo samples = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; samples.rasterizationSamples = VkSampleCountFlagBits(key.samples);
    if (key.sample_shading) { samples.sampleShadingEnable = VK_TRUE; samples.minSampleShading = float(key.sample_shading)/255.f; }
    VkPipelineDepthStencilStateCreateInfo depth = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO}; depth.maxDepthBounds = 1;
    VkPipelineColorBlendAttachmentState blends[MaxColors];
    for (int c = 0; c < key.color_count; ++c) {
        const auto& from = key.blends[c];
        blends[c] = {VkBool32(from.enabled),VkBlendFactor(from.source),VkBlendFactor(from.target),VkBlendOp(from.equation),VkBlendFactor(from.source_alpha),VkBlendFactor(from.target_alpha),VkBlendOp(from.equation_alpha),from.mask};
    }
    VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; blend.attachmentCount = key.color_count; blend.pAttachments = blends;
    static const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_LINE_WIDTH,VK_DYNAMIC_STATE_DEPTH_BIAS,VK_DYNAMIC_STATE_BLEND_CONSTANTS,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_DYNAMIC_STATE_STENCIL_REFERENCE,VK_DYNAMIC_STATE_CULL_MODE,VK_DYNAMIC_STATE_FRONT_FACE,VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,VK_DYNAMIC_STATE_STENCIL_OP};
    VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; dynamic.dynamicStateCount = sizeof(dynamic_states)/sizeof(dynamic_states[0]); dynamic.pDynamicStates = dynamic_states;
    VkFormat formats[MaxColors]; for (int c = 0; c < key.color_count; ++c) formats[c] = VkFormat(key.formats[c]);
    VkPipelineRenderingCreateInfo rendering = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO}; rendering.colorAttachmentCount = key.color_count; rendering.pColorAttachmentFormats = formats;
    rendering.depthAttachmentFormat = VkFormat(key.depth_format); rendering.stencilAttachmentFormat = VkFormat(key.stencil_format);
    VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; info.pNext = &rendering; info.stageCount = 2; info.pStages = stages; info.layout = parts.layout;
    info.pVertexInputState = &vertex; info.pInputAssemblyState = &assembly; info.pViewportState = &viewport; info.pRasterizationState = &raster; info.pMultisampleState = &samples; info.pDepthStencilState = &depth; info.pColorBlendState = &blend; info.pDynamicState = &dynamic;
    VkGraphicsPipelineLibraryCreateInfoEXT library = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
    if (piece != Whole) {
        library.flags = PieceFlags[piece]; library.pNext = info.pNext; info.pNext = &library; info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
        info.stageCount = piece == BeforeRaster || piece == Shading ? 1 : 0; info.pStages = piece == Shading ? stages+1 : stages; if (!info.stageCount) info.layout = VK_NULL_HANDLE;
        if (piece != VertexInput) { info.pVertexInputState = nullptr; info.pInputAssemblyState = nullptr; }
        if (piece != BeforeRaster) { info.pViewportState = nullptr; info.pRasterizationState = nullptr; }
        if (piece != Shading) info.pDepthStencilState = nullptr;
        if (piece != Output) { info.pColorBlendState = nullptr; if (piece != Shading || !key.sample_shading) info.pMultisampleState = nullptr; }
    }
    const VkResult result = vkCreateGraphicsPipelines(dev.device,DriverCache(),1,&info,nullptr,&pipeline);
    if (result < 0) { Log("ERROR a pipeline could not be made (%d)",int(result)); return VK_NULL_HANDLE; }
    if (vkGetShaderInfoAMD && piece == Whole) TellShader(pipeline,parts.program,key.samples);
    return pipeline;
}

static uint64_t HashOf(const void* data,size_t bytes) {
    const uint8_t* at = static_cast<const uint8_t*>(data); uint64_t hash = 0x9e3779b97f4a7c15ull;
    for (; bytes >= 8; at += 8,bytes -= 8) { uint64_t word; std::memcpy(&word,at,8); hash = (hash^word)*0x9fb21c651e98df25ull; hash ^= hash>>29; }
    if (bytes) { uint64_t word = 0; std::memcpy(&word,at,bytes); hash = (hash^word)*0x9fb21c651e98df25ull; hash ^= hash>>29; }
    return hash;
}

static Later<VkPipeline> StartPipeline(const PipelineParts& parts,const PipelineKey& key,Piece piece = Whole,bool ahead = false) {
    return Later<VkPipeline>::start(piece == Whole && !parts.compute ? Whenever : ahead ? Ahead : Next,[parts,key,piece] { return MakePipeline(parts,key,piece); });
}
// What of a pipeline's state one of its parts hangs on.
static PipelineKey PieceOf(const PipelineKey& key,Piece piece) {
    PipelineKey part; std::memset(&part,0,sizeof(part));
    if (piece == VertexInput) {
        part.kind = key.kind; part.attribute_count = key.attribute_count; part.binding_count = key.binding_count;
        std::memcpy(part.attributes,key.attributes,sizeof(part.attributes)); std::memcpy(part.strides,key.strides,sizeof(part.strides));
    } else if (piece == BeforeRaster) {
        part.kind = key.kind == 1 ? 1 : 2; part.lines_only = key.lines_only; part.clip = key.clip; if (part.kind == 1 || part.lines_only) part.samples = key.samples;
    } else if (piece == Shading) { if (key.sample_shading) { part.sample_shading = key.sample_shading; part.samples = key.samples; } }
    else {
        std::memcpy(part.formats,key.formats,sizeof(part.formats)); part.depth_format = key.depth_format; part.stencil_format = key.stencil_format;
        part.samples = key.samples; part.sample_shading = key.sample_shading; part.color_count = key.color_count; std::memcpy(part.blends,key.blends,sizeof(part.blends));
    }
    return part;
}
static uint64_t PieceHash(const PipelineKey& part,Piece piece) { return HashOf(&part,sizeof(part))*31+uint64_t(piece); }
static std::unordered_map<uint64_t,VkPipeline> plain_pieces;    // those without a shader, which every program shares
void ForgetPieces() { for (const auto& one : plain_pieces) vkDestroyPipeline(dev.device,one.second,nullptr); plain_pieces.clear(); }

// A pipeline to draw with now, put together from its parts: those with the shaders were made as the program was linked. The card
// draws a little slower with it than with one made whole, which takes its place when another thread has made that.
static VkPipeline Stopgap(Program& program,const PipelineKey& key,uint64_t hash) {
    const auto known = program.stopgaps.find(hash); if (known != program.stopgaps.end()) return known->second;
    const PipelineParts parts = {program.stages[0].module,program.stages[1].module,VK_NULL_HANDLE,program.layouts.pipeline,program.name,nullptr,nullptr};
    VkPipeline libraries[4];
    for (Piece piece : {VertexInput,BeforeRaster,Shading,Output}) {
        const PipelineKey part = PieceOf(key,piece); const uint64_t at = PieceHash(part,piece); VkPipeline& made = libraries[int(piece)-1];
        if (piece == VertexInput || piece == Output) { VkPipeline& held = plain_pieces[at]; if (!held) held = MakePipeline(parts,part,piece); made = held; }
        else { auto& held = program.pieces[at]; if (!held.valid()) held = StartPipeline(parts,part,piece); made = held.get(); }
        if (!made) return VK_NULL_HANDLE;
    }
    VkPipelineLibraryCreateInfoKHR from = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR}; from.libraryCount = 4; from.pLibraries = libraries;
    VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; info.pNext = &from; info.layout = parts.layout;
    VkPipeline pipeline = VK_NULL_HANDLE; if (vkCreateGraphicsPipelines(dev.device,VK_NULL_HANDLE,1,&info,nullptr,&pipeline) < 0) { Log("ERROR a pipeline could not be put together"); pipeline = VK_NULL_HANDLE; }
    return program.stopgaps[hash] = pipeline;
}

// The pipelines this program was drawn with on earlier runs are made now, by other threads, before anything asks for them.
void PreparePipelines(Program& program) {
    if (program.compute) { program.pipelines[0] = StartPipeline({VK_NULL_HANDLE,VK_NULL_HANDLE,program.stages[0].module,program.layouts.pipeline,program.name,nullptr,nullptr},PipelineKey{},Whole,program.ahead); return; }
    for (const auto& held : RememberedPipelines(program.hash)) {
        PipelineKey key; if (held.size() != sizeof(key)) continue;
        std::memcpy(&key,held.data(),sizeof(key));
        if (key.kind == 0 || (key.fixed && program.fragment_source.empty())) continue;
        program.pipelines[HashOf(&key,sizeof(key))] = StartPipeline({program.stages[0].module,program.stages[1].module,VK_NULL_HANDLE,program.layouts.pipeline,program.name,&program,key.fixed ? VariantFor(program,key.fixed) : nullptr},key);
    }
    if (dev.features.pipeline_libraries) for (int clip = 0; clip <= int(program.clips); ++clip) for (Piece piece : {BeforeRaster,Shading}) {
        PipelineKey key; std::memset(&key,0,sizeof(key)); key.kind = 2; key.clip = uint8_t(clip); key = PieceOf(key,piece); auto& held = program.pieces[PieceHash(key,piece)];
        if (!held.valid()) held = StartPipeline({program.stages[0].module,program.stages[1].module,VK_NULL_HANDLE,program.layouts.pipeline,program.name,nullptr,nullptr},key,piece,program.ahead);
    }
}
bool PartsAreReady(const Program& program) {
    if (program.compute) { const auto made = program.pipelines.find(0); return made == program.pipelines.end() || made->second.ready(); }
    for (const auto& one : program.pieces) if (!one.second.ready()) return false;
    return true;
}
void ForgetPipelines(Program& program) {
    for (auto& one : program.pipelines) if (one.second.drop()) {} else if (const VkPipeline pipeline = one.second.get()) AfterCurrent([pipeline] { vkDestroyPipeline(dev.device,pipeline,nullptr); });
    program.pipelines.clear();
    for (auto& one : program.pieces) if (one.second.drop()) {} else if (const VkPipeline pipeline = one.second.get()) vkDestroyPipeline(dev.device,pipeline,nullptr);
    for (auto& one : program.stopgaps) if (const VkPipeline pipeline = one.second) AfterCurrent([pipeline] { vkDestroyPipeline(dev.device,pipeline,nullptr); });
    program.pieces.clear(); program.stopgaps.clear();
}

static double Milliseconds() { return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

static uint64_t current_live = ~0ull; static bool current_waits = false;   // the resources the pipeline reads; a better one is being made

static VkPipeline PipelineOf(Program& program,PipelineKey key) {
    current_live = ~0ull; current_waits = false;
    if (key.fixed) {
        const uint64_t hash = HashOf(&key,sizeof(key)); const auto known = program.pipelines.find(hash); const auto variant = VariantFor(program,key.fixed);
        if (known == program.pipelines.end()) {
            program.pipelines[hash] = StartPipeline({program.stages[0].module,program.stages[1].module,VK_NULL_HANDLE,program.layouts.pipeline,program.name,&program,variant},key); ++counts.pipelines;
            RememberPipeline(program.hash,&key,sizeof(key)); current_waits = true;
        } else if (!known->second.ready()) current_waits = true;
        else if (const VkPipeline pipeline = known->second.get()) { current_live = variant->live; return pipeline; }
        key.fixed = 0;
    }
    const uint64_t hash = HashOf(&key,sizeof(key));
    const auto known = program.pipelines.find(hash); const bool pieces = dev.features.pipeline_libraries && key.kind != 0;
    if (pieces && (known == program.pipelines.end() || !known->second.ready())) {
        const double from = Milliseconds();
        if (known == program.pipelines.end()) {
            program.pipelines[hash] = StartPipeline({program.stages[0].module,program.stages[1].module,VK_NULL_HANDLE,program.layouts.pipeline,program.name,nullptr,nullptr},key); ++counts.pipelines;
            RememberPipeline(program.hash,&key,sizeof(key));
        }
        const VkPipeline pipeline = Stopgap(program,key,hash);
        // So long a wait is a level being loaded, or as good as: the parts of the other programs are waited for as well, not each in its turn in flight.
        if (Milliseconds()-from > 40) FinishPressing();
        const double took = Milliseconds()-from; counts.pipeline_ms += took;
        if (took > 5) AutomatedCaptureLog("vulkan: a pipeline took %.1f ms to put together, frame=%d program %u",took,AutomatedCaptureFrameIndex(),program.name);
        current_waits = true; if (pipeline) return pipeline;
        return program.pipelines[hash].get();
    }
    if (known != program.pipelines.end()) {
        if (known->second.ready()) return known->second.get();
        const double from = Milliseconds(); const VkPipeline pipeline = known->second.get(); counts.pipeline_ms += Milliseconds()-from; return pipeline;
    }
    const double from = Milliseconds();
    const VkPipeline pipeline = MakePipeline({key.kind == 0 ? PointsModule(program) : program.stages[0].module,program.stages[1].module,VK_NULL_HANDLE,program.layouts.pipeline,program.name,nullptr,nullptr},key);
    program.pipelines[hash] = Later<VkPipeline>::of(pipeline);
    const double took = Milliseconds()-from; counts.pipeline_ms += took; ++counts.pipelines;
    if (took > 5) AutomatedCaptureLog("vulkan: a pipeline took %.1f ms to make, frame=%d program %u",took,AutomatedCaptureFrameIndex(),program.name);
    RememberPipeline(program.hash,&key,sizeof(key));
    return pipeline;
}

// ---- descriptor sets ---------------------------------------------------------------------------------------------------

struct SetPool { VkDescriptorPool pool; uint32_t live; };
static std::vector<SetPool> set_pools;
struct HeldSet { std::vector<uint64_t> key; VkDescriptorSet set; size_t pool; uint64_t used; };
static std::unordered_map<uint64_t,HeldSet> held_sets;
static std::unordered_multimap<uint64_t,uint64_t> sets_naming;    // from what a set names to the set
constexpr uint32_t SetsInPool = 1024;
// The sets asked for again and again, found by their hash at one look. Its 64 bits are taken for the key they were made from.
struct Near { uint64_t hash; HeldSet* held; }; constexpr size_t NearCount = 4096; static Near near_sets[NearCount] = {};
static HeldSet* Held(uint64_t hash) {
    Near& at = near_sets[hash%NearCount]; if (at.held && at.hash == hash) return at.held;
    const auto known = held_sets.find(hash); if (known == held_sets.end()) return nullptr;
    at = {hash,&known->second}; return at.held;
}
static void ForgetNear() { std::memset(near_sets,0,sizeof(near_sets)); }

static VkDescriptorSet NewSet(VkDescriptorSetLayout layout,size_t& pool) {
    VkDescriptorSetAllocateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; info.descriptorSetCount = 1; info.pSetLayouts = &layout;
    VkDescriptorSet set = VK_NULL_HANDLE; static size_t last = 0;
    for (size_t tried = 0; tried < set_pools.size(); ++tried) {
        pool = (last+tried)%set_pools.size(); if (set_pools[pool].live >= SetsInPool) continue;
        info.descriptorPool = set_pools[pool].pool;
        if (vkAllocateDescriptorSets(dev.device,&info,&set) == VK_SUCCESS) { last = pool; ++set_pools[pool].live; return set; }
    }
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,2048},{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,256},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1024},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,12288},
        {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,4096},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,512}};
    VkDescriptorPoolCreateInfo create = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; create.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; create.maxSets = SetsInPool; create.poolSizeCount = 6; create.pPoolSizes = sizes;
    SetPool made = {VK_NULL_HANDLE,1}; Check(vkCreateDescriptorPool(dev.device,&create,nullptr,&made.pool),"making a descriptor pool"); info.descriptorPool = made.pool;
    Check(vkAllocateDescriptorSets(dev.device,&info,&set),"making a descriptor set");
    pool = last = set_pools.size(); set_pools.push_back(made);
    return set;
}
static void FreeSet(const HeldSet& held) {
    const VkDescriptorSet set = held.set; const size_t pool = held.pool;
    AfterCurrent([set,pool] { if (pool < set_pools.size()) { vkFreeDescriptorSets(dev.device,set_pools[pool].pool,1,&set); --set_pools[pool].live; } });
}
void ForgetSets(uint64_t id) {
    const auto range = sets_naming.equal_range(id); if (range.first == range.second) return;
    for (auto one = range.first; one != range.second; ++one) { const auto held = held_sets.find(one->second); if (held != held_sets.end()) { FreeSet(held->second); held_sets.erase(held); } }
    sets_naming.erase(range.first,range.second); ForgetNear();
    dirty |= DirtyUniforms; TexturesMoved(); BuffersMoved();
}
void TidySets() {   // those not used for a thousand frames or so, when there are many
    SweepPrograms(); static uint64_t last = 0; if (CurrentSerial() < last) last = 0;   // the device was begun anew
    if (CurrentSerial() < last+256 || held_sets.size() < 8192) return;
    last = CurrentSerial();
    for (auto one = held_sets.begin(); one != held_sets.end();) if (one->second.used+1024 < last) { FreeSet(one->second); one = held_sets.erase(one); } else ++one;
    for (auto one = sets_naming.begin(); one != sets_naming.end();) if (!held_sets.count(one->second)) one = sets_naming.erase(one); else ++one;
    TexturesMoved(); BuffersMoved(); ForgetNear(); dirty |= DirtyUniforms;
    for (auto& program : programs.held) if (program) for (auto& found : program->found) found = Program::Found();
}

struct SetWrite { VkDescriptorType type; VkDescriptorImageInfo image; VkDescriptorBufferInfo buffer; VkBufferView view; };

// The set that names just this, kept from before or made now.
static uint64_t PartOf(size_t place,uint64_t value) { value = (value^place*0x9e3779b97f4a7c15ull)*0x9fb21c651e98df25ull; value ^= value>>32; return value*0xd6e8feb86659fd93ull; }
static uint64_t KeyHash(const std::vector<uint64_t>& key) { uint64_t hash = 0; for (size_t i = 0; i < key.size(); ++i) hash += PartOf(i,key[i]); return hash; }   // a part changed is a part taken off and one put on
static VkDescriptorSet SetFor(const std::vector<uint64_t>& key,uint64_t& hash,VkDescriptorSetLayout layout,const std::vector<SetWrite>& writes,const std::vector<uint32_t>& bindings) {
    hash = KeyHash(key); uint64_t made_at = hash;
    for (uint64_t at = hash;; ++at) {
        const auto known = held_sets.find(at); if (known == held_sets.end()) { made_at = at; break; }
        if (known->second.key == key) { known->second.used = CurrentSerial(); return known->second.set; }
    }
    HeldSet held; held.key = key; held.used = CurrentSerial(); held.set = NewSet(layout,held.pool); ++counts.sets;
    std::vector<VkWriteDescriptorSet> descriptors(writes.size());
    for (size_t i = 0; i < writes.size(); ++i) {
        descriptors[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; descriptors[i].dstSet = held.set; descriptors[i].dstBinding = bindings[i]; descriptors[i].descriptorCount = 1; descriptors[i].descriptorType = writes[i].type;
        descriptors[i].pImageInfo = &writes[i].image; descriptors[i].pBufferInfo = &writes[i].buffer; descriptors[i].pTexelBufferView = &writes[i].view;
    }
    vkUpdateDescriptorSets(dev.device,uint32_t(descriptors.size()),descriptors.data(),0,nullptr);
    for (size_t i = 1; i < key.size(); ++i) if (key[i] && !(key[i]>>63)) sets_naming.emplace(key[i],made_at);
    const VkDescriptorSet set = held.set; held_sets.emplace(made_at,std::move(held));
    return set;
}
constexpr uint64_t Plain = 1ull<<63;              // marks the parts of a key that are not names

// What stands in where nothing is bound: black, as the renderer's calls have it, and zeros.
static Image* nothing[3] = {}; static Image* nothing_whole = nullptr,*nothing_deep = nullptr,*nothing_many = nullptr; static Backing* zeros = nullptr,*constants = nullptr;

static Image* StandIn(const Resource& resource) {
    Image*& image = resource.target == GL_TEXTURE_2D_MULTISAMPLE ? nothing_many : resource.shadow ? nothing_deep : resource.integer ? nothing_whole : resource.view == VK_IMAGE_VIEW_TYPE_3D ? nothing[1] : nothing[0];
    if (!image) {
        ImageDesc desc = {resource.view == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,resource.shadow ? VK_FORMAT_D32_SFLOAT : resource.integer ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R8G8B8A8_UNORM,1,1,1,1,1,VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        if (resource.target == GL_TEXTURE_2D_MULTISAMPLE) { desc.samples = VK_SAMPLE_COUNT_4_BIT; desc.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; }
        image = NewImage(desc);
        EndPass();
        Use(image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
        const VkCommandBuffer commands = Main(); const VkImageSubresourceRange all = {image->aspects,0,1,0,1};
        VkClearColorValue black = {}; if (!resource.integer) black.float32[3] = 1; else black.uint32[3] = 1; const VkClearDepthStencilValue far_away = {1,0};
        if (resource.shadow) vkCmdClearDepthStencilImage(commands,image->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&far_away,1,&all); else vkCmdClearColorImage(commands,image->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&black,1,&all);
    }
    return image;
}


// Finds the sets that name what the program's textures, images and buffers are now, and asks for the barriers they need. The
// work is done again only when something they are made from has changed, or a new submission has begun.
static SamplerState stand_ins[3];                                // for a texture whose own sampler will not do
static std::vector<uint64_t> scratch_key; static std::vector<SetWrite> scratch_writes; static std::vector<uint32_t> scratch_bindings;

static Texture* TextureAt(const Unit& unit,GLenum target) { return target == GL_TEXTURE_2D ? unit.tex_2d : target == GL_TEXTURE_2D_ARRAY ? unit.tex_array : target == GL_TEXTURE_3D ? unit.tex_3d : unit.tex_ms; }

static void Keep(Program& program,int which,uint64_t live) {
    auto& found = program.found[which];
    if (!found.set || found.key != scratch_key) { found.set = SetFor(scratch_key,found.hash,program.layouts.sets[which],scratch_writes,scratch_bindings); found.key = scratch_key; }
    found.moment = moments.now; found.layouts = moments.layouts; found.serial = CurrentSerial(); found.live = live;
}
static bool Stands(const Program& program,int which,uint64_t changed,uint64_t live) {
    const auto& found = program.found[which];
    if (!found.set || (live & ~found.live) || found.serial != CurrentSerial() || changed > found.moment) return false;
    for (uint64_t units = program.units[which]; units; units &= units-1) { unsigned long unit; _BitScanForward64(&unit,units); if (moments.units[unit] > found.moment) return false; }
    return true;
}

static void See(Texture& texture,Image* image) {
    const uint32_t base = std::min(uint32_t(std::max(0,texture.base_level)),image->levels-1),levels = uint32_t(std::max(1,std::min(texture.max_level,int(image->levels)-1)-int(base)+1));
    const VkImageViewType view = texture.target == GL_TEXTURE_3D ? VK_IMAGE_VIEW_TYPE_3D : texture.target == GL_TEXTURE_2D_ARRAY ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    texture.seen_depth = (image->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0; const char kind = FormatOf(image->format)->kind; texture.seen_whole = kind == 'U' || kind == 'i';
    texture.seen = ViewOf(image,view,texture.seen_depth ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),base,levels,0,view == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? image->layers : 1);
    texture.seen_version = texture.version;
}

// From one draw to the next most often one or two textures are bound anew, and all the rest stands: then only those are looked at.
static bool StepTextures(Program& program,uint64_t live) {
    auto& found = program.found[SetTextures]; const uint64_t serial = CurrentSerial();
    if (!found.set || (live & ~found.live) || found.serial != serial || found.layouts != moments.layouts || moments.textures > found.moment) return false;
    const auto& slots = program.slots[SetTextures]; auto& key = found.key; uint64_t hash = found.hash;
    const VkDescriptorSet before = found.set; found.set = VK_NULL_HANDLE;    // the key is altered where it stands: without a set it is nobody's until this is through
    for (size_t i = 0; i < slots.size(); ++i) {
        const Program::Slot& resource = slots[i]; if (moments.units[resource.unit] <= found.moment) continue;
        const Unit& unit = gl.units[resource.unit]; Texture* const texture = TextureAt(unit,resource.target); if (!texture || !resource.simple) return false;
        Image* const image = texture->image; if (!image || texture->seen_version != texture->version || image->targeted || texture->seen_whole || !ReadyFor(image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,resource.waits)) return false;
        uint64_t sampler = 0; SamplerOf(unit.sampler ? unit.sampler->state : texture->sampler,sampler); image->used = image->used_in_main = serial;
        const uint64_t parts[2] = {texture->seen.id,sampler|uint64_t(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)<<32|Plain};
        for (size_t p = 0; p < 2; ++p) if (key[1+2*i+p] != parts[p]) { hash += PartOf(1+2*i+p,parts[p])-PartOf(1+2*i+p,key[1+2*i+p]); key[1+2*i+p] = parts[p]; }
    }
    if (hash == found.hash) found.set = before;
    else {
        HeldSet* const known = Held(hash); if (!known) return false;
        known->used = serial; found.set = known->set; found.hash = hash;
    }
    found.moment = moments.now;
    return true;
}

static void FindTextures(Program& program,uint64_t live) {   // live: which resources the pipeline reads; nothing is asked for the others
    const auto& members = program.members[SetTextures]; if (members.empty()) return;
    if (program.found[SetTextures].layouts == moments.layouts && Stands(program,SetTextures,moments.textures,live)) return;
    if (StepTextures(program,live)) return;
    auto& key = scratch_key; auto& writes = scratch_writes; auto& bindings = scratch_bindings; key.clear(); writes.clear(); bindings.clear();
    key.push_back(program.layouts.id<<2|SetTextures|Plain); const uint64_t serial = CurrentSerial();
    SamplerState& plain = stand_ins[0],&compares = stand_ins[1],&nearest = stand_ins[2]; compares.compare_mode = GL_COMPARE_REF_TO_TEXTURE; compares.min_filter = compares.mag_filter = nearest.min_filter = nearest.mag_filter = GL_NEAREST;
    for (const uint32_t r : members) {
        const Resource& resource = program.resources[r]; bindings.push_back(resource.binding); const bool lives = r >= 64 || (live>>r & 1u);
        Unit& unit = gl.units[resource.unit]; ViewRef view; VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        Texture* const texture = TextureAt(unit,resource.target);
        Image* image = texture ? texture->image : nullptr;
        if (texture && (!image || texture->seen_version != texture->version)) { image = ImageOf(*texture,VK_IMAGE_USAGE_SAMPLED_BIT); if (image) See(*texture,image); }
        if (image && (texture->seen_whole != resource.integer || (resource.shadow && !texture->seen_depth))) image = nullptr;
        SamplerState* sampler = unit.sampler ? &unit.sampler->state : image ? &texture->sampler : &plain;
        if (image) view = texture->seen;
        else {
            image = StandIn(resource);
            view = ViewOf(image,resource.view,image->aspects,0,1,0,1);
        }
        if (resource.shadow && sampler->compare_mode != GL_COMPARE_REF_TO_TEXTURE) sampler = &compares;
        if (resource.integer && (sampler->mag_filter == GL_LINEAR || sampler->min_filter != GL_NEAREST)) sampler = &nearest;
        if (!lives) {} else if (image->targeted && !program.compute) {
            if (image == target.depth) {
                // Read while it is drawn against: the pass must hold it so that both may be done.
                layout = ReadOnlyDepth(image);
                if (!depth_read_only) { FlushClears(); EndPass(); depth_read_only = true; }
                if (gl.depth_test && gl.depth_mask) Unsupported("reading a depth image while it is written");
            } else { Unsupported("reading an image while it is drawn into (%ux%u, \"%s\")",image->width,image->height,resource.name.c_str()); Use(image,layout,resource.waits,VK_ACCESS_2_SHADER_SAMPLED_READ_BIT); }
        } else if (!ReadyFor(image,layout,resource.waits)) Use(image,layout,resource.waits,VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        image->used = image->used_in_main = serial;
        SetWrite write = {}; uint64_t sampler_id = 0; write.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; write.image = {SamplerOf(*sampler,sampler_id),view.view,layout}; writes.push_back(write);
        key.push_back(view.id); key.push_back(sampler_id|uint64_t(layout)<<32|Plain);
    }
    Keep(program,SetTextures,live);
}

static void FindBuffers(Program& program,uint64_t live) {
    const auto& members = program.members[SetBuffers]; if (members.empty()) return;
    if (!program.compute && !program.stores && Stands(program,SetBuffers,moments.buffers,live)) return;
    auto& key = scratch_key; auto& writes = scratch_writes; auto& bindings = scratch_bindings; key.clear(); writes.clear(); bindings.clear();
    key.push_back(program.layouts.id<<2|SetBuffers|Plain);
    for (const uint32_t r : members) {
        const Resource& resource = program.resources[r]; SetWrite write = {}; const bool lives = r >= 64 || (live>>r & 1u);
        if (resource.kind == Kind::Texel) {
            Texture* const texture = gl.units[resource.unit].tex_buffer; Buffer* const buffer = texture ? texture->buffer : nullptr; uint64_t id = 0;
            if (buffer) buffer->read_as |= Buffer::InSets; Backing* backing = buffer && buffer->size ? BackingOf(*buffer) : zeros; VkFormat as = texture ? texture->buffer_format : VK_FORMAT_UNDEFINED;
            if (backing == zeros || as == VK_FORMAT_UNDEFINED) as = resource.integer ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
            const VkDeviceSize texel = as == VK_FORMAT_R32G32B32_SFLOAT ? 12 : FormatOf(as) ? FormatOf(as)->bytes : 16;
            // All of the memory, whatever part of it holds something now: the view serves again when the length has changed.
            const VkDeviceSize range = std::min<VkDeviceSize>(backing->size/texel,dev.properties.limits.maxTexelBufferElements)*texel;
            TouchBacking(backing,true); if (lives) UseBuffer(backing,resource.waits,false);
            write.type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; write.view = TexelView(backing,as,0,range,id);
            key.push_back(id);
        } else if (resource.kind == Kind::Image) {
            const ImageUnit& unit = gl.images[resource.unit < int(MaxImageUnits) ? resource.unit : 0];
            Image* const image = unit.texture ? ImageOf(*unit.texture,VK_IMAGE_USAGE_STORAGE_BIT) : nullptr;
            if (!image) { Unsupported("no image at unit %d for \"%s\"",resource.unit,resource.name.c_str()); key.push_back(Plain); continue; }
            const ViewRef view = ViewOf(image,resource.view,VK_IMAGE_ASPECT_COLOR_BIT,uint32_t(unit.level),1,unit.layered || image->type == VK_IMAGE_TYPE_3D ? 0 : uint32_t(unit.layer),resource.view == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? image->layers : 1);
            if (lives) UseStorage(image,resource.waits,resource.written);
            write.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; write.image = {VK_NULL_HANDLE,view.view,VK_IMAGE_LAYOUT_GENERAL};
            key.push_back(view.id);
        } else {
            const bool storage = resource.kind == Kind::Storage;
            Range& range = storage ? gl.storage[resource.unit < int(MaxStorageBindings) ? resource.unit : 0] : gl.uniforms[resource.unit];
            range.in_sets = true; if (range.buffer) range.buffer->read_as |= Buffer::InSets;
            Backing* const backing = range.buffer ? BackingOf(*range.buffer) : zeros; TouchBacking(backing,true); if (lives) UseBuffer(backing,resource.waits,storage && resource.written); if (storage && resource.written) backing->written_by_card = true;
            const VkDeviceSize size = !range.buffer ? zeros->size : range.size ? VkDeviceSize(range.size) : VkDeviceSize(std::max<GLsizeiptr>(range.buffer->size-range.offset,16));
            write.type = storage ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; write.buffer = {backing->buffer,VkDeviceSize(range.offset),(size+3)/4*4};
            key.push_back(backing->id); key.push_back((uint64_t(range.offset)<<32^uint64_t(size))|Plain);
        }
        writes.push_back(write); bindings.push_back(resource.binding);
    }
    Keep(program,SetBuffers,live);
}

static void FindUniforms(Program& program,uint32_t* offsets) {
    const auto& members = program.members[SetUniforms]; if (members.empty()) return;
    Backing* backings[MaxDynamicUniforms]; VkDeviceSize ranges[MaxDynamicUniforms]; size_t n = 0;
    for (const Program::Slot& resource : program.slots[SetUniforms]) {
        Backing* backing; VkDeviceSize offset,bytes = resource.bytes;
        if (resource.loose >= 0) {
            const int s = resource.loose;
            if (program.loose_dirty[s] || program.loose_serial[s] != CurrentSerial()) {
                const RingPlace place = RingRoom(bytes,64); std::memcpy(place.at,program.loose[s].data(),size_t(bytes));
                program.loose_backing[s] = place.backing; program.loose_offset[s] = place.offset; program.loose_serial[s] = CurrentSerial(); program.loose_dirty[s] = false;
            }
            backing = program.loose_backing[s]; offset = program.loose_offset[s];
        } else {
            Range& range = gl.uniforms[resource.unit]; Buffer* const buffer = range.buffer; if (buffer) buffer->read_as |= Buffer::AsUniforms;
            if (!buffer || range.offset >= buffer->size) { backing = zeros; offset = 0; bytes = std::min(bytes,zeros->size); TouchBacking(zeros,true); }
            else if (buffer->shadowed) {
                if (range.pushed_version != buffer->version || range.pushed_serial != CurrentSerial()) {
                    const RingPlace place = RingRoom(bytes,64); const size_t there = size_t(std::min<VkDeviceSize>(bytes,VkDeviceSize(buffer->size-range.offset)));
                    std::memcpy(place.at,buffer->shadow.data()+range.offset,there); if (there < bytes) std::memset(place.at+there,0,size_t(bytes)-there);
                    range.pushed = place.backing; range.pushed_offset = place.offset; range.pushed_version = buffer->version; range.pushed_serial = CurrentSerial();
                }
                backing = range.pushed; offset = range.pushed_offset;
            } else { backing = BackingOf(*buffer); offset = VkDeviceSize(range.offset); bytes = std::min(bytes,backing->size-offset); TouchBacking(backing,true); }
        }
        backings[n] = backing; ranges[n] = bytes; offsets[n++] = uint32_t(offset);
    }
    auto& found = program.found[SetUniforms];
    bool same = found.set && found.key.size() == 1+2*n;
    for (size_t i = 0; same && i < n; ++i) same = found.key[1+2*i] == backings[i]->id && found.key[2+2*i] == (ranges[i]|Plain);
    if (same) return;
    auto& key = scratch_key; auto& writes = scratch_writes; auto& bindings = scratch_bindings; key.clear(); writes.clear(); bindings.clear();
    key.push_back(program.layouts.id<<2|SetUniforms|Plain);
    for (size_t i = 0; i < n; ++i) {
        SetWrite write = {}; write.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; write.buffer = {backings[i]->buffer,0,ranges[i]}; writes.push_back(write); bindings.push_back(program.resources[members[i]].binding);
        key.push_back(backings[i]->id); key.push_back(ranges[i]|Plain);
    }
    Keep(program,SetUniforms,~0ull);
}

static void BindSets(Program& program,VkPipelineBindPoint point) {
    const VkCommandBuffer commands = MainInPass();
    uint32_t offsets[MaxDynamicUniforms]; const uint32_t n = uint32_t(program.members[SetUniforms].size());
    const bool moved = bound.layout != program.layouts.pipeline;
    if (n && (moved || (dirty & DirtyUniforms))) {
        FindUniforms(program,offsets); const VkDescriptorSet set = program.found[SetUniforms].set;
        if (moved || bound.sets[0] != set || bound.offset_count != n || std::memcmp(bound.offsets,offsets,n*4)) {
            vkCmdBindDescriptorSets(commands,point,program.layouts.pipeline,SetUniforms,1,&set,n,offsets);
            bound.sets[0] = set; bound.offset_count = n; std::memcpy(bound.offsets,offsets,n*4);
        }
    }
    for (uint32_t s : {SetBuffers,SetTextures}) {
        const VkDescriptorSet set = program.members[s].empty() ? VkDescriptorSet(VK_NULL_HANDLE) : program.found[s].set;
        if (set && (moved || bound.sets[s] != set)) { vkCmdBindDescriptorSets(commands,point,program.layouts.pipeline,s,1,&set,0,nullptr); bound.sets[s] = set; }
    }
    bound.layout = program.layouts.pipeline;
    dirty &= ~DirtyUniforms;
}

// ---- drawing -----------------------------------------------------------------------------------------------------------

static VkStencilOp StencilOf(GLenum op) {
    switch (op) { case GL_ZERO: return VK_STENCIL_OP_ZERO; case GL_REPLACE: return VK_STENCIL_OP_REPLACE; case GL_INCR: return VK_STENCIL_OP_INCREMENT_AND_CLAMP; case GL_DECR: return VK_STENCIL_OP_DECREMENT_AND_CLAMP; case GL_INVERT: return VK_STENCIL_OP_INVERT;
    case GL_INCR_WRAP: return VK_STENCIL_OP_INCREMENT_AND_WRAP; case GL_DECR_WRAP: return VK_STENCIL_OP_DECREMENT_AND_WRAP; default: return VK_STENCIL_OP_KEEP; }
}

static PipelineKey current_key; static VkPipeline current_pipeline = VK_NULL_HANDLE; static Program* current_program = nullptr;
static struct { Buffer* buffer; GLsizeiptr base; } vertex_sources[MaxAttributes];

static void FillVertexKey(const Program& program,PipelineKey& key) {
    int binding_count = 0,attribute_count = 0,constant = -1;
    for (uint32_t location = 0; location < MaxAttributes; ++location) if (program.inputs>>location & 1u) {
        const Attribute& attribute = gl.vertex_array->attributes[location]; auto& into = key.attributes[attribute_count++]; into.location = uint8_t(location);
        const VkFormat format = attribute.enabled && attribute.buffer ? AttributeFormat(attribute) : VK_FORMAT_UNDEFINED;
        if (format == VK_FORMAT_UNDEFINED) {   // one that is switched off reads (0,0,0,1) at every corner
            if (constant < 0) { constant = binding_count++; vertex_sources[constant] = {nullptr,0}; key.strides[constant] = 0; }
            into.binding = uint8_t(constant); const char base = program.input_base[location]; into.offset = base == 'f' ? 0 : 16; into.format = base == 'f' ? VK_FORMAT_R32G32B32A32_SFLOAT : base == 'i' ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT;
            continue;
        }
        const GLsizeiptr base = attribute.stride ? attribute.offset/attribute.stride*attribute.stride : attribute.offset;
        int binding = -1;
        for (int b = 0; b < binding_count && binding < 0; ++b) if (b != constant && vertex_sources[b].buffer == attribute.buffer && vertex_sources[b].base == base && key.strides[b] == uint32_t(attribute.stride)) binding = b;
        if (binding < 0) { binding = binding_count++; vertex_sources[binding] = {attribute.buffer,base}; key.strides[binding] = uint32_t(attribute.stride); }
        into.binding = uint8_t(binding); into.offset = uint16_t(attribute.offset-base); into.format = format;
    }
    key.attribute_count = uint8_t(attribute_count); key.binding_count = uint8_t(binding_count);
}

static void FillKey(const Program& program,int kind,PipelineKey& key) {
    std::memset(&key,0,sizeof(key)); if (kind) key.fixed = SwitchesOf(const_cast<Program&>(program));
    key.color_count = uint8_t(target.count); key.samples = uint8_t(target.samples); key.kind = uint8_t(kind); key.lines_only = kind == 2 && gl.polygon_mode == GL_LINE;
    key.clip = program.clips && gl.clip_distance; key.point_size = kind == 0 ? gl.point_size : 0;
    if (gl.sample_shading && target.samples > 1) key.sample_shading = uint8_t(std::max(1.f,std::min(gl.min_sample_shading,1.f)*255.f));
    for (uint32_t c = 0; c < target.count; ++c) {
        auto& into = key.blends[c]; if (!target.colors[c]) continue;
        const FormatInfo* format = FormatOf(target.colors[c]->format); key.formats[c] = target.colors[c]->format;
        // A colour the shader does not write is left as it is.
        into.mask = program.outputs>>c & 1u ? uint8_t((gl.masks[c][0] ? 1 : 0)|(gl.masks[c][1] ? 2 : 0)|(gl.masks[c][2] ? 4 : 0)|(gl.masks[c][3] ? 8 : 0)) : uint8_t(0);
        const BlendState& blend = gl.blends[c];
        if (blend.enabled && into.mask && format->kind != 'U' && format->kind != 'i') {
            into.enabled = 1; into.source = uint8_t(FactorOf(blend.source)); into.target = uint8_t(FactorOf(blend.target)); into.equation = uint8_t(BlendOf(blend.equation));
            into.source_alpha = uint8_t(FactorOf(blend.source_alpha)); into.target_alpha = uint8_t(FactorOf(blend.target_alpha)); into.equation_alpha = uint8_t(BlendOf(blend.equation_alpha));
        }
    }
    if (target.depth) { key.depth_format = target.depth->format; if (target.depth->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) key.stencil_format = target.depth->format; }
    FillVertexKey(program,key);
}

static bool Ready(GLenum mode) {
    Program* const program = gl.program; if (!program || !program->linked || program->compute) { if (program) Unsupported("drawing with a program that did not link"); return false; }
    if (!ResolveTarget()) return false;
    int kind,topology;
    switch (mode) {
    case GL_POINTS: kind = 0; topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    case GL_LINES: kind = 1; topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case GL_LINE_STRIP: kind = 1; topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
    case GL_TRIANGLES: kind = 2; topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    case GL_TRIANGLE_STRIP: kind = 2; topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    case GL_TRIANGLE_FAN: kind = 2; topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; break;
    default: Unsupported("drawing of kind %x",mode); return false;
    }
    // Barriers asked for by one texture do not disturb another's; but making images may have moved the target itself.
    const auto choose = [program,kind] {
        if (!(dirty & (DirtyPipeline|DirtyVertex)) && program == current_program && current_key.kind == kind && current_pipeline && !current_waits) return;
        PipelineKey key; FillKey(*program,kind,key);
        if (program != current_program || !current_pipeline || current_waits || std::memcmp(&key,&current_key,sizeof(key))) { current_key = key; current_program = program; current_pipeline = PipelineOf(*program,key); }
        dirty = (dirty & ~DirtyPipeline)|DirtyVertex;
    };
    choose(); if (!current_pipeline) return false;
    FindBuffers(*program,current_live); FindTextures(*program,current_live);
    if (dirty & DirtyTarget) { if (!ResolveTarget()) return false; choose(); if (!current_pipeline) return false; }
    if (depth_read_only && gl.depth_test && gl.depth_mask) { EndPass(); depth_read_only = false; }
    if (BarriersWaiting()) EndPass();
    OpenPass();
    const VkCommandBuffer commands = MainInPass();
    if (bound.pipeline != current_pipeline) { vkCmdBindPipeline(commands,VK_PIPELINE_BIND_POINT_GRAPHICS,current_pipeline); bound.pipeline = current_pipeline; }
    if (bound.topology != topology) { vkCmdSetPrimitiveTopology(commands,VkPrimitiveTopology(topology)); bound.topology = topology; }
    if (dirty & DirtyVertex) {
        VkBuffer buffers_now[MaxAttributes]; VkDeviceSize offsets[MaxAttributes]; const uint32_t count = current_key.binding_count;
        for (uint32_t b = 0; b < count; ++b) {
            if (vertex_sources[b].buffer) vertex_sources[b].buffer->read_as |= Buffer::AsVertices;
            Backing* const backing = vertex_sources[b].buffer ? BackingOf(*vertex_sources[b].buffer) : constants; TouchBacking(backing,true);
            buffers_now[b] = backing->buffer; offsets[b] = VkDeviceSize(vertex_sources[b].buffer ? vertex_sources[b].base : 0);
        }
        if (count && (std::memcmp(buffers_now,bound.vertices,count*sizeof(VkBuffer)) || std::memcmp(offsets,bound.vertex_offsets,count*sizeof(VkDeviceSize)))) {
            vkCmdBindVertexBuffers(commands,0,count,buffers_now,offsets); std::memcpy(bound.vertices,buffers_now,count*sizeof(VkBuffer)); std::memcpy(bound.vertex_offsets,offsets,count*sizeof(VkDeviceSize));
        }
        dirty &= ~DirtyVertex;
    }
    if (dirty & DirtyViewport) {
        const VkViewport viewport = {float(gl.viewport[0]),float(gl.viewport[1]),float(std::max(1,gl.viewport[2])),float(std::max(1,gl.viewport[3])),0,1}; vkCmdSetViewport(commands,0,1,&viewport);
    }
    if (dirty & DirtyScissor) { const VkRect2D area = DrawArea(); vkCmdSetScissor(commands,0,1,&area); }
    if (dirty & DirtyRaster) {
        vkCmdSetCullMode(commands,!gl.cull ? VK_CULL_MODE_NONE : gl.cull_face == GL_BACK ? VK_CULL_MODE_BACK_BIT : gl.cull_face == GL_FRONT ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_FRONT_AND_BACK);
        // Rows go upward here as they do for the renderer, and Vulkan counts them downward: what turns one way turns the other.
        vkCmdSetFrontFace(commands,gl.front == GL_CCW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE);
        vkCmdSetDepthBiasEnable(commands,gl.polygon_offset); vkCmdSetDepthBias(commands,gl.offset_units,0,gl.offset_factor);
        vkCmdSetLineWidth(commands,dev.features.wide_lines ? std::max(dev.properties.limits.lineWidthRange[0],std::min(gl.line_width,dev.properties.limits.lineWidthRange[1])) : 1.f);
    }
    if (dirty & DirtyDepth) {
        const bool there = target.depth != nullptr;
        vkCmdSetDepthTestEnable(commands,gl.depth_test && there); vkCmdSetDepthWriteEnable(commands,gl.depth_test && gl.depth_mask && there); vkCmdSetDepthCompareOp(commands,CompareOf(gl.depth_func));
        vkCmdSetStencilTestEnable(commands,gl.stencil_test && target.stencil);
        vkCmdSetStencilOp(commands,VK_STENCIL_FACE_FRONT_AND_BACK,StencilOf(gl.stencil_fail),StencilOf(gl.stencil_pass),StencilOf(gl.stencil_depth_fail),CompareOf(gl.stencil_func));
        vkCmdSetStencilReference(commands,VK_STENCIL_FACE_FRONT_AND_BACK,uint32_t(gl.stencil_ref) & 255u); vkCmdSetStencilCompareMask(commands,VK_STENCIL_FACE_FRONT_AND_BACK,gl.stencil_read & 255u); vkCmdSetStencilWriteMask(commands,VK_STENCIL_FACE_FRONT_AND_BACK,gl.stencil_write & 255u);
    }
    if (dirty & DirtyBlendColor) vkCmdSetBlendConstants(commands,gl.blend_color);
    dirty &= ~(DirtyViewport|DirtyScissor|DirtyRaster|DirtyDepth|DirtyBlendColor);
    BindSets(*program,VK_PIPELINE_BIND_POINT_GRAPHICS);
    ++counts.draws;
    return true;
}

static void GLAD_API_PTR DrawArrays(GLenum mode,GLint first,GLsizei count) { if (count > 0 && Ready(mode)) vkCmdDraw(MainInPass(),uint32_t(count),1,uint32_t(first),0); }
static void GLAD_API_PTR DrawArraysInstanced(GLenum mode,GLint first,GLsizei count,GLsizei instances) { if (count > 0 && instances > 0 && Ready(mode)) vkCmdDraw(MainInPass(),uint32_t(count),uint32_t(instances),uint32_t(first),0); }
static void GLAD_API_PTR MultiDrawArrays(GLenum mode,const GLint* firsts,const GLsizei* numbers,GLsizei draws) {
    if (draws <= 0 || !Ready(mode)) return;
    const VkCommandBuffer commands = MainInPass();
    for (GLsizei d = 0; d < draws; ++d) if (numbers[d] > 0) vkCmdDraw(commands,uint32_t(numbers[d]),1,uint32_t(firsts[d]),0);
}
static void Elements(GLenum mode,GLsizei count,GLenum type,const void* offset,GLint base) {
    if (count <= 0) return;
    Buffer* const elements = gl.vertex_array->elements; const VkDeviceSize width = type == GL_UNSIGNED_INT ? 4 : type == GL_UNSIGNED_SHORT ? 2 : 0;
    if (!elements || !width) { Unsupported("indices of type %x",type); return; }
    if (!Ready(mode)) return;
    Backing* const backing = BackingOf(*elements); TouchBacking(backing,true); const VkIndexType kind = width == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    if (bound.elements != backing->buffer || bound.element_type != kind) { vkCmdBindIndexBuffer(MainInPass(),backing->buffer,0,kind); bound.elements = backing->buffer; bound.element_type = kind; }
    vkCmdDrawIndexed(MainInPass(),uint32_t(count),1,uint32_t(reinterpret_cast<size_t>(offset)/width),base,0);
}
static void GLAD_API_PTR DrawElements(GLenum mode,GLsizei count,GLenum type,const void* offset) { Elements(mode,count,type,offset,0); }
static void GLAD_API_PTR DrawElementsBaseVertex(GLenum mode,GLsizei count,GLenum type,const void* offset,GLint base) { Elements(mode,count,type,offset,base); }

static void GLAD_API_PTR DispatchCompute(GLuint x,GLuint y,GLuint z) {
    Program* const program = gl.program; if (!program || !program->linked || !program->compute) { RaiseError(GL_INVALID_OPERATION); return; }
    if (!x || !y || !z) return;
    FlushClears(); EndPass();
    FindBuffers(*program,~0ull); FindTextures(*program,~0ull); FlushBarriers();
    const VkCommandBuffer commands = Main(); const VkPipeline pipeline = program->pipelines[0].get(); if (!pipeline) return;
    vkCmdBindPipeline(commands,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    uint32_t offsets[MaxDynamicUniforms]; const uint32_t n = uint32_t(program->members[SetUniforms].size());
    if (n) { FindUniforms(*program,offsets); vkCmdBindDescriptorSets(commands,VK_PIPELINE_BIND_POINT_COMPUTE,program->layouts.pipeline,SetUniforms,1,&program->found[SetUniforms].set,n,offsets); }
    for (uint32_t s : {SetBuffers,SetTextures}) if (program->found[s].set) vkCmdBindDescriptorSets(commands,VK_PIPELINE_BIND_POINT_COMPUTE,program->layouts.pipeline,s,1,&program->found[s].set,0,nullptr);
    vkCmdDispatch(commands,x,y,z);
    Stamp("DISPATCH %ux%ux%u program %u",x,y,z,program->name);
    dirty |= DirtyUniforms;
}
static void GLAD_API_PTR MemoryBarrierBits(GLbitfield bits) {
    if (!bits) return;
    ++ordered;
    // What reads by way of an image's layout waits for it there; this is for buffers.
    const GLbitfield shaders = GL_SHADER_STORAGE_BARRIER_BIT|GL_TEXTURE_FETCH_BARRIER_BIT|GL_UNIFORM_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT; const bool only = !(bits & ~shaders);
    if (only) { if (WritesUnsettled()) BuffersMoved(); return; }   // made by what first uses something written before it
    MemoryBarrierNow(ReadingStages,VK_ACCESS_2_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_READ_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT);
}
static void GLAD_API_PTR TextureBarrier() {}   // what it promises is kept by the layouts

// A clear that leaves some channels alone is drawn.
static const char* const clear_vertex = "#version 450 core\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0,gl_VertexID == 2 ? 3.0 : -1.0,0.0,1.0); }\n";
static const char* const clear_fragment = "#version 450 core\nuniform vec4 value;\nlayout(location=0) out vec4 c0; layout(location=1) out vec4 c1; layout(location=2) out vec4 c2; layout(location=3) out vec4 c3; layout(location=4) out vec4 c4;\nvoid main() { c0 = c1 = c2 = c3 = c4 = value; }\n";
static GLuint clear_program = 0;
static void ClearQuad(uint32_t color,const VkClearColorValue& value,uint32_t mask,const VkRect2D&) {
    if (FormatOf(target.colors[color]->format)->kind == 'U' || color > 4) { Unsupported("a clear of some channels of image %u",color); return; }
    if (!clear_program) {
        const GLuint vertex = glCreateShader(GL_VERTEX_SHADER),fragment = glCreateShader(GL_FRAGMENT_SHADER); glShaderSource(vertex,1,&clear_vertex,nullptr); glShaderSource(fragment,1,&clear_fragment,nullptr);
        glCompileShader(vertex); glCompileShader(fragment); clear_program = glCreateProgram(); glAttachShader(clear_program,vertex); glAttachShader(clear_program,fragment); glLinkProgram(clear_program); glDeleteShader(vertex); glDeleteShader(fragment);
    }
    const State before = gl; const GLuint used = gl.program ? gl.program->name : 0;
    glUseProgram(clear_program); glUniform4f(glGetUniformLocation(clear_program,"value"),value.float32[0],value.float32[1],value.float32[2],value.float32[3]);
    for (uint32_t c = 0; c < MaxColors; ++c) { gl.blends[c].enabled = false; for (int k = 0; k < 4; ++k) gl.masks[c][k] = c == color && (mask>>k & 1u) ? GL_TRUE : GL_FALSE; }
    gl.depth_test = gl.stencil_test = gl.cull = gl.clip_distance = gl.sample_shading = false; gl.polygon_mode = GL_FILL; gl.viewport[0] = gl.viewport[1] = 0; gl.viewport[2] = GLint(target.width); gl.viewport[3] = GLint(target.height);
    dirty |= DirtyPipeline|DirtyDepth|DirtyRaster|DirtyViewport|DirtyScissor;
    glDrawArrays(GL_TRIANGLES,0,3);
    glUseProgram(used); Program* const program = gl.program; gl = before; gl.program = program; dirty = DirtyAll & ~uint32_t(DirtyTarget); TexturesMoved(); BuffersMoved();
}

// ---- from one framebuffer to another -----------------------------------------------------------------------------------

struct Rect { int x0,y0,x1,y1; };

// One image's samples to an image without them, where they may not be averaged: the first of them stands for all.
static void FirstSamples(Image* from,uint32_t from_level,uint32_t from_layer,Image* to,uint32_t to_level,uint32_t to_layer,VkImageAspectFlags aspect) {
    const bool depth = aspect == VK_IMAGE_ASPECT_DEPTH_BIT; const VkImageLayout layout = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT|(depth ? DepthStages : 0); const VkAccessFlags2 access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT|(depth ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0);
    Use(from,layout,stages,access); Use(to,layout,stages,access);
    const VkCommandBuffer commands = Main();
    VkRenderingAttachmentInfo info = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}; info.imageView = ViewOf(from,VK_IMAGE_VIEW_TYPE_2D,depth ? from->aspects : aspect,from_level,1,from_layer,1).view; info.imageLayout = info.resolveImageLayout = layout;
    info.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT; info.resolveImageView = ViewOf(to,VK_IMAGE_VIEW_TYPE_2D,depth ? to->aspects : aspect,to_level,1,to_layer,1).view; info.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; info.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering = {VK_STRUCTURE_TYPE_RENDERING_INFO}; rendering.renderArea.extent = {std::min(from->width,to->width),std::min(from->height,to->height)}; rendering.layerCount = 1;
    if (depth) rendering.pDepthAttachment = &info; else { rendering.colorAttachmentCount = 1; rendering.pColorAttachments = &info; }
    vkCmdBeginRendering(commands,&rendering); vkCmdEndRendering(commands);
}

static void BlitOne(const Attachment& from,const Attachment& to,Rect source,Rect target_rect,VkImageAspectFlags aspect,GLenum filter) {
    Image* const a = ImageOf(from,0),*const b = ImageOf(to,0); if (!a || !b) return;
    if (a == b && from.level == to.level && from.layer == to.layer) { Unsupported("copying an image onto itself"); return; }
    const int w = source.x1-source.x0,h = source.y1-source.y0; const bool plain = w == target_rect.x1-target_rect.x0 && h == target_rect.y1-target_rect.y0 && w > 0 && h > 0;
    if (plain) {
        // Only what lies in both images, and within the scissor, is copied.
        const int dx = target_rect.x0-source.x0,dy = target_rect.y0-source.y0; Rect r = target_rect; const int aw = int(std::max(1u,a->width>>from.level)),ah = int(std::max(1u,a->height>>from.level)),bw = int(std::max(1u,b->width>>to.level)),bh = int(std::max(1u,b->height>>to.level));
        r.x0 = std::max(r.x0,std::max(0,dx)); r.y0 = std::max(r.y0,std::max(0,dy)); r.x1 = std::min(r.x1,std::min(bw,aw+dx)); r.y1 = std::min(r.y1,std::min(bh,ah+dy));
        if (gl.scissor_test) { r.x0 = std::max(r.x0,gl.scissor[0]); r.y0 = std::max(r.y0,gl.scissor[1]); r.x1 = std::min(r.x1,gl.scissor[0]+gl.scissor[2]); r.y1 = std::min(r.y1,gl.scissor[1]+gl.scissor[3]); }
        if (r.x1 <= r.x0 || r.y1 <= r.y0) return;
        target_rect = r; source = {r.x0-dx,r.y0-dy,r.x1-dx,r.y1-dy};
    } else if (gl.scissor_test) {
        const Rect whole = {std::min(target_rect.x0,target_rect.x1),std::min(target_rect.y0,target_rect.y1),std::max(target_rect.x0,target_rect.x1),std::max(target_rect.y0,target_rect.y1)};
        if (gl.scissor[0] > whole.x0 || gl.scissor[1] > whole.y0 || gl.scissor[0]+gl.scissor[2] < whole.x1 || gl.scissor[1]+gl.scissor[3] < whole.y1) Unsupported("a scaled copy cut by the scissor");
    }
    const VkImageSubresourceLayers from_part = {aspect,uint32_t(from.level),a->type == VK_IMAGE_TYPE_3D ? 0 : uint32_t(from.layer),1},to_part = {aspect,uint32_t(to.level),b->type == VK_IMAGE_TYPE_3D ? 0 : uint32_t(to.layer),1};
    const VkOffset3D from_at = {source.x0,source.y0,a->type == VK_IMAGE_TYPE_3D ? from.layer : 0},to_at = {target_rect.x0,target_rect.y0,b->type == VK_IMAGE_TYPE_3D ? to.layer : 0}; const VkExtent3D size = {uint32_t(std::abs(source.x1-source.x0)),uint32_t(std::abs(source.y1-source.y0)),1};
    const FormatInfo* format = FormatOf(a->format);
    if (a->samples != VK_SAMPLE_COUNT_1_BIT && b->samples == VK_SAMPLE_COUNT_1_BIT) {
        if (!plain) { Unsupported("a scaled copy of an image with samples"); return; }
        if (aspect != VK_IMAGE_ASPECT_COLOR_BIT || format->kind == 'U' || format->kind == 'i') {
            if (source.x0 || source.y0 || target_rect.x0 || target_rect.y0 || size.width != std::min(a->width,b->width) || size.height != std::min(a->height,b->height)) Unsupported("part of an image with samples that may not be averaged");
            FirstSamples(a,uint32_t(from.level),uint32_t(from.layer),b,uint32_t(to.level),uint32_t(to.layer),aspect); return;
        }
        Use(a,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_READ_BIT); Use(b,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
        const VkImageResolve region = {from_part,from_at,to_part,to_at,size};
        vkCmdResolveImage(Main(),a->image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,b->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region);
        return;
    }
    Use(a,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_READ_BIT); Use(b,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const VkCommandBuffer commands = Main();
    if (plain && a->format == b->format) { const VkImageCopy region = {from_part,from_at,to_part,to_at,size}; vkCmdCopyImage(commands,a->image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,b->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region); return; }
    VkImageBlit region = {}; region.srcSubresource = from_part; region.dstSubresource = to_part; region.srcOffsets[0] = from_at; region.srcOffsets[1] = {source.x1,source.y1,from_at.z+1}; region.dstOffsets[0] = to_at; region.dstOffsets[1] = {target_rect.x1,target_rect.y1,to_at.z+1};
    vkCmdBlitImage(commands,a->image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,b->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region,filter == GL_LINEAR && aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}
static void GLAD_API_PTR BlitFramebuffer(GLint sx0,GLint sy0,GLint sx1,GLint sy1,GLint dx0,GLint dy0,GLint dx1,GLint dy1,GLbitfield mask,GLenum filter) {
    FlushClears(); EndPass();
    const Rect source = {sx0,sy0,sx1,sy1},into = {dx0,dy0,dx1,dy1}; Framebuffer* const window = WindowBuffer();
    if (mask & GL_COLOR_BUFFER_BIT) {
        const uint32_t named = gl.read == window ? 0 : gl.read->read_buffer-GL_COLOR_ATTACHMENT0;
        if (named < MaxColors) for (uint32_t i = 0; i < MaxColors; ++i) if (gl.draw->draw_buffers[i] != GL_NONE) {
            const uint32_t to = gl.draw == window ? 0 : gl.draw->draw_buffers[i]-GL_COLOR_ATTACHMENT0; if (to < MaxColors) BlitOne(gl.read->colors[named],gl.draw->colors[to],source,into,VK_IMAGE_ASPECT_COLOR_BIT,filter);
        }
    }
    if (mask & GL_DEPTH_BUFFER_BIT) BlitOne(gl.read->depth,gl.draw->depth,source,into,VK_IMAGE_ASPECT_DEPTH_BIT,GL_NEAREST);
    Stamp("BLIT mask %x %dx%d to %dx%d",mask,sx1-sx0,sy1-sy0,dx1-dx0,dy1-dy0);
    if ((mask & GL_STENCIL_BUFFER_BIT) && (gl.read->stencil.texture || gl.read->stencil.renderbuffer) && (gl.draw->stencil.texture || gl.draw->stencil.renderbuffer)) BlitOne(gl.read->stencil,gl.draw->stencil,source,into,VK_IMAGE_ASPECT_STENCIL_BIT,GL_NEAREST);
}

// ---- state -------------------------------------------------------------------------------------------------------------

template<typename T> static void Put(T& at,T value,uint32_t bits) { if (at != value) { at = value; dirty |= bits; } }

static void Switch(GLenum what,bool on) {
    switch (what) {
    case GL_BLEND: for (auto& blend : gl.blends) Put(blend.enabled,on,DirtyPipeline); break;
    case GL_CULL_FACE: Put(gl.cull,on,DirtyRaster); break;
    case GL_DEPTH_TEST: Put(gl.depth_test,on,DirtyDepth); break;
    case GL_STENCIL_TEST: Put(gl.stencil_test,on,DirtyDepth); break;
    case GL_SCISSOR_TEST: Put(gl.scissor_test,on,DirtyScissor); break;
    case GL_POLYGON_OFFSET_FILL: Put(gl.polygon_offset,on,DirtyRaster); break;
    case GL_MULTISAMPLE: gl.multisample = on; break;
    case GL_SAMPLE_SHADING: Put(gl.sample_shading,on,DirtyPipeline); break;
    case GL_CLIP_DISTANCE0: Put(gl.clip_distance,on,DirtyPipeline); break;
    case GL_DITHER: gl.dither = on; break;
    case GL_DEBUG_OUTPUT: case GL_DEBUG_OUTPUT_SYNCHRONOUS: break;
    default: Unsupported("switching %x",what); break;
    }
}
static void GLAD_API_PTR Enable(GLenum what) { Switch(what,true); }
static void GLAD_API_PTR Disable(GLenum what) { Switch(what,false); }
static void GLAD_API_PTR Enablei(GLenum what,GLuint index) { if (what == GL_BLEND && index < MaxColors) Put(gl.blends[index].enabled,true,DirtyPipeline); else Unsupported("switching %x at %u",what,index); }
static void GLAD_API_PTR Disablei(GLenum what,GLuint index) { if (what == GL_BLEND && index < MaxColors) Put(gl.blends[index].enabled,false,DirtyPipeline); else Unsupported("switching %x at %u",what,index); }
static GLboolean GLAD_API_PTR IsEnabled(GLenum what) {
    switch (what) { case GL_BLEND: return gl.blends[0].enabled; case GL_CULL_FACE: return gl.cull; case GL_DEPTH_TEST: return gl.depth_test; case GL_STENCIL_TEST: return gl.stencil_test; case GL_SCISSOR_TEST: return gl.scissor_test;
    case GL_POLYGON_OFFSET_FILL: return gl.polygon_offset; case GL_MULTISAMPLE: return gl.multisample; case GL_SAMPLE_SHADING: return gl.sample_shading; case GL_CLIP_DISTANCE0: return gl.clip_distance; case GL_DITHER: return gl.dither;
    default: Unsupported("asking after %x",what); return GL_FALSE; }
}
static GLboolean GLAD_API_PTR IsEnabledi(GLenum what,GLuint index) { return what == GL_BLEND && index < MaxColors ? GLboolean(gl.blends[index].enabled) : IsEnabled(what); }
static void Factors(uint32_t from,uint32_t to,GLenum s,GLenum d,GLenum sa,GLenum da) { for (uint32_t i = from; i < to; ++i) { auto& b = gl.blends[i]; Put(b.source,s,DirtyPipeline); Put(b.target,d,DirtyPipeline); Put(b.source_alpha,sa,DirtyPipeline); Put(b.target_alpha,da,DirtyPipeline); } }
static void Equations(uint32_t from,uint32_t to,GLenum e,GLenum ea) { for (uint32_t i = from; i < to; ++i) { Put(gl.blends[i].equation,e,DirtyPipeline); Put(gl.blends[i].equation_alpha,ea,DirtyPipeline); } }
static void GLAD_API_PTR BlendFunc(GLenum s,GLenum d) { Factors(0,MaxColors,s,d,s,d); }
static void GLAD_API_PTR BlendFuncSeparate(GLenum s,GLenum d,GLenum sa,GLenum da) { Factors(0,MaxColors,s,d,sa,da); }
static void GLAD_API_PTR BlendFunci(GLuint i,GLenum s,GLenum d) { if (i < MaxColors) Factors(i,i+1,s,d,s,d); }
static void GLAD_API_PTR BlendFuncSeparatei(GLuint i,GLenum s,GLenum d,GLenum sa,GLenum da) { if (i < MaxColors) Factors(i,i+1,s,d,sa,da); }
static void GLAD_API_PTR BlendEquation(GLenum e) { Equations(0,MaxColors,e,e); }
static void GLAD_API_PTR BlendEquationSeparate(GLenum e,GLenum ea) { Equations(0,MaxColors,e,ea); }
static void GLAD_API_PTR BlendEquationi(GLuint i,GLenum e) { if (i < MaxColors) Equations(i,i+1,e,e); }
static void GLAD_API_PTR BlendEquationSeparatei(GLuint i,GLenum e,GLenum ea) { if (i < MaxColors) Equations(i,i+1,e,ea); }
static void GLAD_API_PTR BlendColor(GLfloat r,GLfloat g,GLfloat b,GLfloat a) { const float now[4] = {r,g,b,a}; std::memcpy(gl.blend_color,now,16); dirty |= DirtyBlendColor; }
static void GLAD_API_PTR ColorMaski(GLuint i,GLboolean r,GLboolean g,GLboolean b,GLboolean a) { if (i >= MaxColors) return; const GLboolean now[4] = {r,g,b,a}; for (int c = 0; c < 4; ++c) Put(gl.masks[i][c],GLboolean(now[c] ? 1 : 0),DirtyPipeline); }
static void GLAD_API_PTR ColorMask(GLboolean r,GLboolean g,GLboolean b,GLboolean a) { for (GLuint i = 0; i < MaxColors; ++i) ColorMaski(i,r,g,b,a); }
static void GLAD_API_PTR ClearColor(GLfloat r,GLfloat g,GLfloat b,GLfloat a) { const float now[4] = {r,g,b,a}; std::memcpy(gl.clear_color,now,16); }
static void GLAD_API_PTR ClearDepth(GLdouble depth) { gl.clear_depth = depth; }
static void GLAD_API_PTR ClearDepthf(GLfloat depth) { gl.clear_depth = depth; }
static void GLAD_API_PTR ClearStencil(GLint stencil) { gl.clear_stencil = stencil; }
static void GLAD_API_PTR CullFace(GLenum face) { Put(gl.cull_face,face,DirtyRaster); }
static void GLAD_API_PTR FrontFace(GLenum front) { Put(gl.front,front,DirtyRaster); }
static void GLAD_API_PTR DepthFunc(GLenum func) { Put(gl.depth_func,func,DirtyDepth); }
static void GLAD_API_PTR DepthMask(GLboolean mask) { Put(gl.depth_mask,GLboolean(mask ? 1 : 0),DirtyDepth); }
static void GLAD_API_PTR StencilFunc(GLenum func,GLint ref,GLuint mask) { Put(gl.stencil_func,func,DirtyDepth); Put(gl.stencil_ref,ref,DirtyDepth); Put(gl.stencil_read,mask,DirtyDepth); }
static void GLAD_API_PTR StencilOp(GLenum fail,GLenum depth_fail,GLenum pass) { Put(gl.stencil_fail,fail,DirtyDepth); Put(gl.stencil_depth_fail,depth_fail,DirtyDepth); Put(gl.stencil_pass,pass,DirtyDepth); }
static void GLAD_API_PTR StencilMask(GLuint mask) { Put(gl.stencil_write,mask,DirtyDepth); }
static void GLAD_API_PTR Viewport(GLint x,GLint y,GLsizei w,GLsizei h) { const GLint now[4] = {x,y,w,h}; if (std::memcmp(now,gl.viewport,16)) { std::memcpy(gl.viewport,now,16); dirty |= DirtyViewport; } }
static void GLAD_API_PTR Scissor(GLint x,GLint y,GLsizei w,GLsizei h) { const GLint now[4] = {x,y,w,h}; if (std::memcmp(now,gl.scissor,16)) { std::memcpy(gl.scissor,now,16); dirty |= DirtyScissor; } }
static void GLAD_API_PTR PolygonOffset(GLfloat factor,GLfloat units) { Put(gl.offset_factor,factor,DirtyRaster); Put(gl.offset_units,units,DirtyRaster); }
static void GLAD_API_PTR PolygonMode(GLenum,GLenum mode) { Put(gl.polygon_mode,mode,DirtyPipeline); }
static void GLAD_API_PTR LineWidth(GLfloat width) { Put(gl.line_width,width,DirtyRaster); }
static void GLAD_API_PTR PointSize(GLfloat size) { Put(gl.point_size,size,DirtyPipeline); }
static void GLAD_API_PTR MinSampleShading(GLfloat value) { Put(gl.min_sample_shading,value,DirtyPipeline); }
static void GLAD_API_PTR DepthRange(GLdouble,GLdouble) {}
static void GLAD_API_PTR Hint(GLenum,GLenum) {}
static void GLAD_API_PTR PixelStorei(GLenum what,GLint value) {
    switch (what) { case GL_UNPACK_ALIGNMENT: gl.unpack_alignment = value; break; case GL_UNPACK_ROW_LENGTH: gl.unpack_row = value; break; case GL_UNPACK_SKIP_ROWS: gl.unpack_skip_rows = value; break; case GL_UNPACK_SKIP_PIXELS: gl.unpack_skip_pixels = value; break;
    case GL_PACK_ALIGNMENT: gl.pack_alignment = value; break; case GL_PACK_ROW_LENGTH: gl.pack_row = value; break; case GL_PACK_SKIP_ROWS: gl.pack_skip_rows = value; break; case GL_PACK_SKIP_PIXELS: gl.pack_skip_pixels = value; break; default: Unsupported("pixel store %x",what); }
}
static void GLAD_API_PTR Flush() { Submit(); }
static void GLAD_API_PTR Finish() { Submit(); WaitFor(dev.submitted); }
static GLenum GLAD_API_PTR GetError() { const GLenum raised = error; error = GL_NO_ERROR; return raised; }
static void GLAD_API_PTR DebugMessageCallback(GLDEBUGPROC,const void*) {}

static const char* const extensions[] = {"GL_ARB_buffer_storage","GL_EXT_texture_filter_anisotropic","GL_ARB_texture_filter_anisotropic","GL_ARB_multitexture","GL_ARB_derivative_control","GL_ARB_gpu_shader5"};

static bool Ask(GLenum what,double* into,int& count) {
    count = 1; const auto& limits = dev.properties.limits; const auto name = [](const auto* object) { return object ? double(object->name) : 0.; }; const Unit& unit = gl.units[gl.active];
    switch (what) {
    case GL_DRAW_FRAMEBUFFER_BINDING: into[0] = name(gl.draw); return true; case GL_READ_FRAMEBUFFER_BINDING: into[0] = name(gl.read); return true;
    case GL_VIEWPORT: count = 4; for (int i = 0; i < 4; ++i) into[i] = gl.viewport[i]; return true; case GL_SCISSOR_BOX: count = 4; for (int i = 0; i < 4; ++i) into[i] = gl.scissor[i]; return true;
    case GL_DRAW_BUFFER: into[0] = gl.draw->draw_buffers[0]; return true; case GL_READ_BUFFER: into[0] = gl.read->read_buffer; return true;
    case GL_DRAW_BUFFER0: case GL_DRAW_BUFFER1: case GL_DRAW_BUFFER2: case GL_DRAW_BUFFER3: case GL_DRAW_BUFFER4: case GL_DRAW_BUFFER5: into[0] = gl.draw->draw_buffers[what-GL_DRAW_BUFFER0]; return true;
    case GL_BLEND_SRC_RGB: into[0] = gl.blends[0].source; return true; case GL_BLEND_DST_RGB: into[0] = gl.blends[0].target; return true; case GL_BLEND_SRC_ALPHA: into[0] = gl.blends[0].source_alpha; return true; case GL_BLEND_DST_ALPHA: into[0] = gl.blends[0].target_alpha; return true;
    case GL_BLEND_EQUATION_RGB: into[0] = gl.blends[0].equation; return true; case GL_BLEND_EQUATION_ALPHA: into[0] = gl.blends[0].equation_alpha; return true;
    case GL_TEXTURE_BINDING_2D: into[0] = name(unit.tex_2d); return true; case GL_TEXTURE_BINDING_2D_ARRAY: into[0] = name(unit.tex_array); return true; case GL_TEXTURE_BINDING_3D: into[0] = name(unit.tex_3d); return true;
    case GL_TEXTURE_BINDING_2D_MULTISAMPLE: into[0] = name(unit.tex_ms); return true; case GL_TEXTURE_BINDING_BUFFER: into[0] = name(unit.tex_buffer); return true; case GL_SAMPLER_BINDING: into[0] = name(unit.sampler); return true;
    case GL_ACTIVE_TEXTURE: into[0] = GL_TEXTURE0+gl.active; return true; case GL_CURRENT_PROGRAM: into[0] = name(gl.program); return true;
    case GL_VERTEX_ARRAY_BINDING: into[0] = name(gl.vertex_array); return true; case GL_ARRAY_BUFFER_BINDING: into[0] = name(gl.array); return true; case GL_SHADER_STORAGE_BUFFER_BINDING: into[0] = name(gl.shader_storage); return true;
    case GL_UNIFORM_BUFFER_BINDING: into[0] = name(gl.uniform); return true; case GL_PIXEL_PACK_BUFFER_BINDING: into[0] = name(gl.pack); return true; case GL_RENDERBUFFER_BINDING: into[0] = name(gl.renderbuffer); return true;
    case GL_PACK_ALIGNMENT: into[0] = gl.pack_alignment; return true; case GL_PACK_ROW_LENGTH: into[0] = gl.pack_row; return true; case GL_PACK_SKIP_ROWS: into[0] = gl.pack_skip_rows; return true; case GL_PACK_SKIP_PIXELS: into[0] = gl.pack_skip_pixels; return true; case GL_UNPACK_ALIGNMENT: into[0] = gl.unpack_alignment; return true;
    case GL_DEPTH_FUNC: into[0] = gl.depth_func; return true; case GL_DEPTH_WRITEMASK: into[0] = gl.depth_mask; return true; case GL_CULL_FACE_MODE: into[0] = gl.cull_face; return true; case GL_FRONT_FACE: into[0] = gl.front; return true;
    case GL_COLOR_WRITEMASK: count = 4; for (int i = 0; i < 4; ++i) into[i] = gl.masks[0][i]; return true; case GL_COLOR_CLEAR_VALUE: count = 4; for (int i = 0; i < 4; ++i) into[i] = gl.clear_color[i]; return true; case GL_DEPTH_CLEAR_VALUE: into[0] = gl.clear_depth; return true;
    case GL_BLEND_COLOR: count = 4; for (int i = 0; i < 4; ++i) into[i] = gl.blend_color[i]; return true; case GL_MIN_SAMPLE_SHADING_VALUE: into[0] = gl.min_sample_shading; return true; case GL_LINE_WIDTH: into[0] = gl.line_width; return true;
    case GL_MAJOR_VERSION: into[0] = 4; return true; case GL_MINOR_VERSION: into[0] = 5; return true; case GL_NUM_EXTENSIONS: into[0] = double(sizeof(extensions)/sizeof(extensions[0])); return true;
    case GL_MAX_TEXTURE_SIZE: into[0] = limits.maxImageDimension2D; return true; case GL_MAX_ARRAY_TEXTURE_LAYERS: into[0] = limits.maxImageArrayLayers; return true; case GL_MAX_3D_TEXTURE_SIZE: into[0] = limits.maxImageDimension3D; return true;
    case GL_MAX_TEXTURE_BUFFER_SIZE: into[0] = std::min<double>(limits.maxTexelBufferElements,2147483647.); return true; case GL_MAX_UNIFORM_BLOCK_SIZE: into[0] = std::min<double>(limits.maxUniformBufferRange,2147483647.); return true;
    case GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT: into[0] = std::max<double>(double(limits.minUniformBufferOffsetAlignment),16); return true; case GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT: into[0] = double(limits.minStorageBufferOffsetAlignment); return true;
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: case GL_MAX_TEXTURE_IMAGE_UNITS: case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: into[0] = MaxUnits; return true; case GL_MAX_DRAW_BUFFERS: case GL_MAX_COLOR_ATTACHMENTS: into[0] = MaxColors; return true;
    case GL_MAX_VERTEX_OUTPUT_COMPONENTS: into[0] = limits.maxVertexOutputComponents; return true; case GL_MAX_FRAGMENT_INPUT_COMPONENTS: into[0] = limits.maxFragmentInputComponents; return true; case GL_MAX_VARYING_COMPONENTS: into[0] = std::min(limits.maxVertexOutputComponents,limits.maxFragmentInputComponents); return true;
    case GL_MAX_SAMPLES: case GL_MAX_COLOR_TEXTURE_SAMPLES: case GL_MAX_DEPTH_TEXTURE_SAMPLES: case GL_MAX_INTEGER_SAMPLES: {
        const VkSampleCountFlags can = limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts & limits.sampledImageColorSampleCounts & limits.sampledImageDepthSampleCounts; uint32_t most = 1; while (most < 64 && (can & (most<<1))) most <<= 1; into[0] = most; return true; }
    case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT: into[0] = dev.features.anisotropy ? limits.maxSamplerAnisotropy : 1; return true;
    case GL_ALIASED_LINE_WIDTH_RANGE: count = 2; into[0] = dev.features.wide_lines ? limits.lineWidthRange[0] : 1; into[1] = dev.features.wide_lines ? limits.lineWidthRange[1] : 1; return true; case GL_ALIASED_POINT_SIZE_RANGE: count = 2; into[0] = limits.pointSizeRange[0]; into[1] = limits.pointSizeRange[1]; return true;
    default: Unsupported("asking for %x",what); return false;
    }
}
static void GLAD_API_PTR GetIntegerv(GLenum what,GLint* into) { double values[4] = {}; int count; if (Ask(what,values,count)) for (int i = 0; i < count; ++i) into[i] = GLint(values[i]); }
static void GLAD_API_PTR GetFloatv(GLenum what,GLfloat* into) { double values[4] = {}; int count; if (Ask(what,values,count)) for (int i = 0; i < count; ++i) into[i] = GLfloat(values[i]); }
static void GLAD_API_PTR GetDoublev(GLenum what,GLdouble* into) { double values[4] = {}; int count; if (Ask(what,values,count)) for (int i = 0; i < count; ++i) into[i] = values[i]; }
static void GLAD_API_PTR GetBooleanv(GLenum what,GLboolean* into) { double values[4] = {}; int count; if (Ask(what,values,count)) for (int i = 0; i < count; ++i) into[i] = values[i] != 0 ? GL_TRUE : GL_FALSE; }
static bool AskAt(GLenum what,GLuint index,double* into,int& count) {
    count = 1; const auto name = [](const auto* object) { return object ? double(object->name) : 0.; };
    if (index < MaxColors) switch (what) {
    case GL_COLOR_WRITEMASK: count = 4; for (int i = 0; i < 4; ++i) into[i] = gl.masks[index][i]; return true;
    case GL_BLEND_SRC_RGB: into[0] = gl.blends[index].source; return true; case GL_BLEND_DST_RGB: into[0] = gl.blends[index].target; return true;
    case GL_BLEND_SRC_ALPHA: into[0] = gl.blends[index].source_alpha; return true; case GL_BLEND_DST_ALPHA: into[0] = gl.blends[index].target_alpha; return true;
    case GL_BLEND_EQUATION_RGB: into[0] = gl.blends[index].equation; return true; case GL_BLEND_EQUATION_ALPHA: into[0] = gl.blends[index].equation_alpha; return true;
    default: break;
    }
    if (index < MaxUniformBindings) switch (what) {
    case GL_UNIFORM_BUFFER_BINDING: into[0] = name(gl.uniforms[index].buffer); return true; case GL_UNIFORM_BUFFER_START: into[0] = double(gl.uniforms[index].offset); return true; case GL_UNIFORM_BUFFER_SIZE: into[0] = double(gl.uniforms[index].size); return true;
    default: break;
    }
    if (index < MaxStorageBindings) switch (what) {
    case GL_SHADER_STORAGE_BUFFER_BINDING: into[0] = name(gl.storage[index].buffer); return true; case GL_SHADER_STORAGE_BUFFER_START: into[0] = double(gl.storage[index].offset); return true;
    case GL_SHADER_STORAGE_BUFFER_SIZE: into[0] = double(gl.storage[index].size); return true;
    default: break;
    }
    if (index < MaxImageUnits) switch (what) {
    case GL_IMAGE_BINDING_NAME: into[0] = name(gl.images[index].texture); return true; case GL_IMAGE_BINDING_LEVEL: into[0] = gl.images[index].level; return true;
    case GL_IMAGE_BINDING_LAYERED: into[0] = gl.images[index].layered; return true; case GL_IMAGE_BINDING_LAYER: into[0] = gl.images[index].layer; return true;
    default: break;
    }
    if (index < 4 && (what == GL_VIEWPORT || what == GL_SCISSOR_BOX)) return Ask(what,into,count);
    if (index < 3 && (what == GL_MAX_COMPUTE_WORK_GROUP_COUNT || what == GL_MAX_COMPUTE_WORK_GROUP_SIZE)) {
        into[0] = what == GL_MAX_COMPUTE_WORK_GROUP_COUNT ? dev.properties.limits.maxComputeWorkGroupCount[index] : dev.properties.limits.maxComputeWorkGroupSize[index]; return true;
    }
    Unsupported("asking for %x at %u",what,index); return false;
}
static void GLAD_API_PTR GetIntegeri_v(GLenum what,GLuint index,GLint* into) { double values[4] = {}; int count; if (AskAt(what,index,values,count)) for (int i = 0; i < count; ++i) into[i] = GLint(values[i]); }
static void GLAD_API_PTR GetBooleani_v(GLenum what,GLuint index,GLboolean* into) { double values[4] = {}; int count; if (AskAt(what,index,values,count)) for (int i = 0; i < count; ++i) into[i] = values[i] != 0 ? GL_TRUE : GL_FALSE; }
static const GLubyte* GLAD_API_PTR GetString(GLenum what) {
    static char vendor[128],renderer[320],version[128];
    std::snprintf(vendor,sizeof(vendor),"%s",dev.driver.driverName); std::snprintf(renderer,sizeof(renderer),"%s",dev.properties.deviceName);
    std::snprintf(version,sizeof(version),"4.5.0 on Vulkan %u.%u.%u",VK_API_VERSION_MAJOR(dev.properties.apiVersion),VK_API_VERSION_MINOR(dev.properties.apiVersion),VK_API_VERSION_PATCH(dev.properties.apiVersion));
    const char* text = what == GL_VENDOR ? vendor : what == GL_RENDERER ? renderer : what == GL_VERSION ? version : what == GL_SHADING_LANGUAGE_VERSION ? "4.50" : nullptr;
    return reinterpret_cast<const GLubyte*>(text);
}
static const GLubyte* GLAD_API_PTR GetStringi(GLenum what,GLuint index) { return what == GL_EXTENSIONS && index < sizeof(extensions)/sizeof(extensions[0]) ? reinterpret_cast<const GLubyte*>(extensions[index]) : nullptr; }
static void GLAD_API_PTR GetInternalformativ(GLenum,GLenum,GLenum what,GLsizei count,GLint* into) {
    if (count > 0) into[0] = what == GL_SIMULTANEOUS_TEXTURE_AND_DEPTH_TEST || what == GL_SIMULTANEOUS_TEXTURE_AND_STENCIL_TEST || what == GL_SIMULTANEOUS_TEXTURE_AND_STENCIL_WRITE ? GL_FULL_SUPPORT : 0;
}

// ---- starting and stopping ---------------------------------------------------------------------------------------------

void InitDraw() {
    for (auto& mask : gl.masks) for (GLboolean& channel : mask) channel = GL_TRUE;
    zeros = TakeBacking(65536,true); std::memset(zeros->mapped,0,65536);
    constants = TakeBacking(64,true); const float one = 1; const uint32_t whole = 1; std::memset(constants->mapped,0,64); std::memcpy(constants->mapped+12,&one,4); std::memcpy(constants->mapped+28,&whole,4);
    dirty = DirtyAll; error = GL_NO_ERROR;
}
void CloseDraw() {
    for (Image** image : {&nothing[0],&nothing[1],&nothing[2],&nothing_whole,&nothing_deep,&nothing_many}) ReleaseImage(*image);
    ReleaseBacking(zeros); ReleaseBacking(constants);
    held_sets.clear(); sets_naming.clear(); ForgetNear(); for (SamplerState& state : stand_ins) state = SamplerState();   // they hold what the device made
    AfterCurrent([] { for (const auto& one : set_pools) vkDestroyDescriptorPool(dev.device,one.pool,nullptr); set_pools.clear(); });
    target = Target(); clears = Clears(); bound = Bound(); pass_open = depth_read_only = false; current_program = nullptr; current_pipeline = VK_NULL_HANDLE; clear_program = 0;
}

struct ObjectEntry { const char* name; GLADapiproc call; };
extern const ObjectEntry object_entries[]; extern const size_t object_entry_count;
extern const ObjectEntry shader_entries[]; extern const size_t shader_entry_count;
#define ENTRY(name) {"gl" #name,reinterpret_cast<GLADapiproc>(name)}
static const ObjectEntry draw_entries[] = {
    ENTRY(Clear),ENTRY(ClearBufferfv),ENTRY(ClearBufferiv),ENTRY(ClearBufferuiv),ENTRY(DrawArrays),ENTRY(DrawArraysInstanced),ENTRY(MultiDrawArrays),ENTRY(DrawElements),ENTRY(DrawElementsBaseVertex),ENTRY(DispatchCompute),
    {"glMemoryBarrier",reinterpret_cast<GLADapiproc>(MemoryBarrierBits)},ENTRY(TextureBarrier),ENTRY(BlitFramebuffer),ENTRY(Enable),ENTRY(Disable),ENTRY(Enablei),ENTRY(Disablei),ENTRY(IsEnabled),ENTRY(IsEnabledi),
    ENTRY(BlendFunc),ENTRY(BlendFuncSeparate),ENTRY(BlendFunci),ENTRY(BlendFuncSeparatei),ENTRY(BlendEquation),ENTRY(BlendEquationSeparate),ENTRY(BlendEquationi),ENTRY(BlendEquationSeparatei),ENTRY(BlendColor),ENTRY(ColorMask),ENTRY(ColorMaski),
    ENTRY(ClearColor),ENTRY(ClearDepth),ENTRY(ClearDepthf),ENTRY(ClearStencil),ENTRY(CullFace),ENTRY(FrontFace),ENTRY(DepthFunc),ENTRY(DepthMask),ENTRY(StencilFunc),ENTRY(StencilOp),ENTRY(StencilMask),ENTRY(Viewport),ENTRY(Scissor),
    ENTRY(PolygonOffset),ENTRY(PolygonMode),ENTRY(LineWidth),ENTRY(PointSize),ENTRY(MinSampleShading),ENTRY(DepthRange),ENTRY(Hint),ENTRY(PixelStorei),ENTRY(Flush),ENTRY(Finish),ENTRY(GetError),ENTRY(DebugMessageCallback),
    ENTRY(GetIntegerv),ENTRY(GetFloatv),ENTRY(GetDoublev),ENTRY(GetBooleanv),ENTRY(GetIntegeri_v),ENTRY(GetBooleani_v),ENTRY(GetString),ENTRY(GetStringi),ENTRY(GetInternalformativ),
};
#undef ENTRY

static std::map<std::string,GLADapiproc> table;

}

// GLAD asks for hundreds of calls that this renderer does not make: those have no pointer, and a call to one stops at once.
static uintptr_t Nothing() { return 0; }
static bool nothing_more = false;
void vkd::AnswerNothing() { nothing_more = true; gladLoadGL(VK_Load); }
GLADapiproc VK_Load(const char* name) {
    using namespace vkd;
    if (nothing_more && std::strcmp(name,"glGetString") && std::strcmp(name,"glGetStringi") && std::strcmp(name,"glGetIntegerv")) return reinterpret_cast<GLADapiproc>(Nothing);
    if (table.empty()) {
        for (const auto& one : draw_entries) table[one.name] = one.call;
        for (size_t i = 0; i < object_entry_count; ++i) table[object_entries[i].name] = object_entries[i].call;
        for (size_t i = 0; i < shader_entry_count; ++i) table[shader_entries[i].name] = shader_entries[i].call;
    }
    const auto known = table.find(name); return known == table.end() ? nullptr : known->second;
}
