/*
* Descent 3MASTERED
*
* The Vulkan device: the card, its memory, the frames handed to it, and the window they are shown in. See vk_local.h.
*/
#define VOLK_IMPLEMENTATION
#define VMA_IMPLEMENTATION
#include "vk_local.h"
#include "gameloop.h"
#include "args.h"
#include "pserror.h"
#include "mono.h"
#include <algorithm>
#include <chrono>
#include <deque>
#include <mutex>
#include <cstdarg>
#include <cstdio>
#include <set>

namespace vkd {

Device dev;
Counts counts = {};
unsigned validation_errors = 0;
static uint64_t next_id = 1;
static bool running = false;

uint64_t NewId() { return next_id++; }
uint64_t CurrentSerial() { return dev.submitted+1; }
static std::atomic<uint64_t> handed{0};           // the last serial the recording thread has given to the queue
static std::atomic<bool> stale{true};             // the window's images no longer fit it
static std::atomic<int> trouble{0}; static const char* trouble_with = "";   // what went wrong on that thread
static void Note(VkResult result,const char* what) { if (result < 0 && !trouble.load()) { trouble_with = what; trouble.store(int(result)); } }
static void CheckRecording() { if (const int result = trouble.exchange(0)) Check(VkResult(result),trouble_with); }

static double Clock() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
}

// ---- reporting ---------------------------------------------------------------------------------------------------------

static const DWORD own_thread = GetCurrentThreadId();
static std::mutex said_lock; static std::vector<std::string> said_elsewhere;
static void Say(const char* text) {
    if (GetCurrentThreadId() != own_thread) { std::lock_guard<std::mutex> hold(said_lock); if (said_elsewhere.size() < 1000) said_elsewhere.push_back(text); return; }
    if (!said_elsewhere.empty()) { std::vector<std::string> now; { std::lock_guard<std::mutex> hold(said_lock); now.swap(said_elsewhere); } for (const auto& one : now) Say(one.c_str()); }
    AutomatedCaptureLog("vulkan: %s",text);
    mprintf((0,"vulkan: %s\n",text));
    static const bool to_file = FindArg("-vulkan-log") != 0;
    if (to_file) {
        static FILE* file = std::fopen("vulkan.log","w");
        if (file) { std::fprintf(file,"%s\n",text); std::fflush(file); }
    }
}

void Log(const char* format,...) {
    char text[2048];
    va_list list; va_start(list,format); std::vsnprintf(text,sizeof(text),format,list); va_end(list);
    Say(text);
}

void Unsupported(const char* format,...) {
    char text[1024];
    va_list list; va_start(list,format); std::vsnprintf(text,sizeof(text),format,list); va_end(list);
    static std::set<std::string> said;
    if (said.size() < 200 && said.insert(text).second) Log("ERROR not supported: %s",text);
    RaiseError(GL_INVALID_OPERATION);
}

static const char* NameOf(VkResult result) {
    switch (result) {
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "out of memory";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "out of video memory";
    case VK_ERROR_INITIALIZATION_FAILED: return "could not be started";
    case VK_ERROR_DEVICE_LOST: return "the graphics card stopped responding or was reset";
    case VK_ERROR_SURFACE_LOST_KHR: return "the window's surface was lost";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "format not supported";
    default: return "failed";
    }
}

void Check(VkResult result,const char* what) {
    if (result >= 0) return;
    if (result == VK_ERROR_DEVICE_LOST) dev.lost = true;
    Log("ERROR %s: %s (%d)",what,NameOf(result),int(result));
    Error("Vulkan: %s: %s (%d).\nThe game can also be run with OpenGL: start it without -vulkan.",what,NameOf(result),int(result));
}

static VKAPI_ATTR VkBool32 VKAPI_CALL OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,VkDebugUtilsMessageTypeFlagsEXT,
        const VkDebugUtilsMessengerCallbackDataEXT* data,void*) {
    static std::mutex one_at_a_time; std::lock_guard<std::mutex> hold(one_at_a_time);
    static std::unordered_map<std::string,unsigned> times;
    const std::string id = data->pMessageIdName ? data->pMessageIdName : "";
    // A colour that a shader writes and no image receives is meant so; and names are given by others' overlays, not here.
    if (id.find("ShaderFragmentOutputMismatch") != std::string::npos || id.find("VkDebugUtilsObjectNameInfoEXT") != std::string::npos) return VK_FALSE;
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ++validation_errors;
    if (++times[id] <= 6) Log("%s %s",severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "ERROR validation" : "note",data->pMessage);
    return VK_FALSE;
}

// ---- starting ----------------------------------------------------------------------------------------------------------

static bool Has(const std::vector<VkExtensionProperties>& list,const char* name) {
    for (const auto& one : list) if (!std::strcmp(one.extensionName,name)) return true;
    return false;
}

static bool CreateInstance(std::string& why) {
    uint32_t version = 0;
    if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3) { why = "Vulkan 1.3 is not installed"; return false; }
    uint32_t count = 0; vkEnumerateInstanceExtensionProperties(nullptr,&count,nullptr);
    std::vector<VkExtensionProperties> extensions(count); vkEnumerateInstanceExtensionProperties(nullptr,&count,extensions.data());
    std::vector<const char*> names = {VK_KHR_SURFACE_EXTENSION_NAME,VK_KHR_WIN32_SURFACE_EXTENSION_NAME},layers;
    for (const char* name : names) if (!Has(extensions,name)) { why = std::string(name)+" is missing"; return false; }
    dev.validating = FindArg("-vulkan-validate") || FindArg("-vulkan-validate-sync");
    std::vector<VkValidationFeatureEnableEXT> checks;
    VkValidationFeaturesEXT validation = {VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    if (dev.validating) {
        uint32_t layer_count = 0; vkEnumerateInstanceLayerProperties(&layer_count,nullptr);
        std::vector<VkLayerProperties> found(layer_count); vkEnumerateInstanceLayerProperties(&layer_count,found.data());
        bool there = false;
        for (const auto& layer : found) there = there || !std::strcmp(layer.layerName,"VK_LAYER_KHRONOS_validation");
        if (there) {
            layers.push_back("VK_LAYER_KHRONOS_validation");
            if (FindArg("-vulkan-validate-sync")) checks.push_back(VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT);
        } else { Log("the validation layer is not installed"); dev.validating = false; }
    }
    if (Has(extensions,VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) names.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);   // windows that show more than white
    const bool debug = dev.validating && Has(extensions,VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (debug) names.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    VkApplicationInfo application = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.pApplicationName = "Descent 3MASTERED"; application.pEngineName = "Descent 3MASTERED"; application.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = uint32_t(names.size()); info.ppEnabledExtensionNames = names.data();
    info.enabledLayerCount = uint32_t(layers.size()); info.ppEnabledLayerNames = layers.data();
    if (!checks.empty()) { validation.enabledValidationFeatureCount = uint32_t(checks.size()); validation.pEnabledValidationFeatures = checks.data(); info.pNext = &validation; }
    const VkResult result = vkCreateInstance(&info,nullptr,&dev.instance);
    if (result != VK_SUCCESS) { why = std::string("the Vulkan instance ")+NameOf(result); return false; }
    volkLoadInstanceOnly(dev.instance);
    if (debug) {
        VkDebugUtilsMessengerCreateInfoEXT messenger = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
        messenger.pfnUserCallback = OnMessage;
        vkCreateDebugUtilsMessengerEXT(dev.instance,&messenger,nullptr,&dev.messenger);
    }
    return true;
}

// The card the window is best shown by: one of its own before one that shares the processor's memory.
static bool ChooseCard(std::string& why) {
    uint32_t count = 0; vkEnumeratePhysicalDevices(dev.instance,&count,nullptr);
    std::vector<VkPhysicalDevice> cards(count); vkEnumeratePhysicalDevices(dev.instance,&count,cards.data());
    const int named = FindArg("-vulkan-card") ? atoi(GameArgs[FindArg("-vulkan-card")+1]) : -1;
    int best = -1;
    why = "no graphics card here has Vulkan 1.3 with what the game needs";
    for (uint32_t c = 0; c < count; ++c) {
        VkPhysicalDeviceProperties properties; vkGetPhysicalDeviceProperties(cards[c],&properties);
        if (properties.apiVersion < VK_API_VERSION_1_3 || (named >= 0 && named != int(c))) continue;
        uint32_t families = 0; vkGetPhysicalDeviceQueueFamilyProperties(cards[c],&families,nullptr);
        std::vector<VkQueueFamilyProperties> family(families); vkGetPhysicalDeviceQueueFamilyProperties(cards[c],&families,family.data());
        uint32_t chosen = ~0u;
        for (uint32_t f = 0; f < families && chosen == ~0u; ++f) {
            VkBool32 shows = VK_FALSE; vkGetPhysicalDeviceSurfaceSupportKHR(cards[c],f,dev.surface,&shows);
            if (shows && (family[f].queueFlags & (VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT)) chosen = f;
        }
        if (chosen == ~0u) continue;
        const int worth = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 :
            properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (worth > best) { best = worth; dev.physical = cards[c]; dev.properties = properties; dev.family = chosen; dev.timestamp_bits = family[chosen].timestampValidBits; }
    }
    return best >= 0;
}

bool CreateDevice(HWND window,std::string& why) {
    dev.window = window;
    if (volkInitialize() != VK_SUCCESS) { why = "no Vulkan driver is installed"; return false; }
    if (!CreateInstance(why)) return false;
    VkWin32SurfaceCreateInfoKHR surface = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    surface.hinstance = GetModuleHandle(nullptr); surface.hwnd = window;
    if (vkCreateWin32SurfaceKHR(dev.instance,&surface,nullptr,&dev.surface) != VK_SUCCESS) { why = "the window cannot be drawn to"; return false; }
    if (!ChooseCard(why)) return false;

    uint32_t count = 0; vkEnumerateDeviceExtensionProperties(dev.physical,nullptr,&count,nullptr);
    std::vector<VkExtensionProperties> extensions(count); vkEnumerateDeviceExtensionProperties(dev.physical,nullptr,&count,extensions.data());
    std::vector<const char*> names = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    if (!Has(extensions,names[0])) { why = "the card cannot show images in a window"; return false; }

    VkPhysicalDeviceFeatures2 have = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2},want = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan12Features have12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES},want12 = have12;
    VkPhysicalDeviceVulkan13Features have13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES},want13 = have13;
    VkPhysicalDeviceProvokingVertexFeaturesEXT provoking = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT};
    VkPhysicalDeviceDepthClipControlFeaturesEXT clip = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    VkPhysicalDeviceLineRasterizationFeaturesEXT lines = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
    // The card's memory is shared with everything on the screen. Where the driver allows it, what does not fit is moved out by the system
    // and back, as OpenGL has it, and is not refused: the images drawn into are the last to go.
    VkPhysicalDeviceMemoryPriorityFeaturesEXT priorities = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
    void* tail = nullptr;
    const auto chain = [&tail](auto& one) { one.pNext = tail; tail = &one; };
    const bool has_provoking = Has(extensions,VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME),has_clip = Has(extensions,VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME),
        has_lines = Has(extensions,VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME),has_libraries = Has(extensions,VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) && Has(extensions,VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT libraries = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
    if (has_provoking) chain(provoking);
    if (has_clip) chain(clip);
    if (has_lines) chain(lines);
    if (has_libraries) chain(libraries);
    const bool has_paging = Has(extensions,VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME) && Has(extensions,VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME) && !FindArg("-vulkan-no-paging");
    if (has_paging) { chain(priorities); chain(pageable); }
    chain(have12); chain(have13); have.pNext = tail;
    vkGetPhysicalDeviceFeatures2(dev.physical,&have);

    struct Need { VkBool32 VkPhysicalDeviceFeatures::* which; bool must; const char* name; };
    const Need needs[] = {{&VkPhysicalDeviceFeatures::independentBlend,true,"independentBlend"},{&VkPhysicalDeviceFeatures::shaderClipDistance,true,"shaderClipDistance"},
        {&VkPhysicalDeviceFeatures::sampleRateShading,true,"sampleRateShading"},{&VkPhysicalDeviceFeatures::fragmentStoresAndAtomics,false,"fragmentStoresAndAtomics"},
        {&VkPhysicalDeviceFeatures::vertexPipelineStoresAndAtomics,false,"vertexPipelineStoresAndAtomics"},{&VkPhysicalDeviceFeatures::fillModeNonSolid,false,"fillModeNonSolid"},
        {&VkPhysicalDeviceFeatures::samplerAnisotropy,false,"samplerAnisotropy"},{&VkPhysicalDeviceFeatures::wideLines,false,"wideLines"},{&VkPhysicalDeviceFeatures::largePoints,false,"largePoints"},
        {&VkPhysicalDeviceFeatures::occlusionQueryPrecise,false,"occlusionQueryPrecise"},{&VkPhysicalDeviceFeatures::shaderImageGatherExtended,false,"shaderImageGatherExtended"},
        {&VkPhysicalDeviceFeatures::shaderStorageImageExtendedFormats,false,"shaderStorageImageExtendedFormats"},{&VkPhysicalDeviceFeatures::shaderCullDistance,false,"shaderCullDistance"},
        {&VkPhysicalDeviceFeatures::shaderStorageImageWriteWithoutFormat,false,"shaderStorageImageWriteWithoutFormat"},{&VkPhysicalDeviceFeatures::shaderInt16,false,"shaderInt16"},{&VkPhysicalDeviceFeatures::pipelineStatisticsQuery,false,"pipelineStatisticsQuery"}};
    for (const auto& need : needs) {
        if (need.must && !(have.features.*need.which)) { why = std::string("the card has no ")+need.name; return false; }
        want.features.*need.which = have.features.*need.which;
    }
    if (!have12.timelineSemaphore || !have12.hostQueryReset || !have13.dynamicRendering || !have13.synchronization2) { why = "the card lacks a part of Vulkan 1.3"; return false; }
    want12.timelineSemaphore = want12.hostQueryReset = want13.dynamicRendering = want13.synchronization2 = VK_TRUE;
    want12.separateDepthStencilLayouts = have12.separateDepthStencilLayouts;
    want12.uniformBufferStandardLayout = have12.uniformBufferStandardLayout;
    want12.scalarBlockLayout = have12.scalarBlockLayout;
    want12.shaderFloat16 = have12.shaderFloat16;
    // maintenance4 stays off: with it AMD's driver (26.12) lays every image out in its smallest tiles without compression, which costs a tenth of a frame.
    want13.shaderDemoteToHelperInvocation = have13.shaderDemoteToHelperInvocation;
    want13.pipelineCreationCacheControl = have13.pipelineCreationCacheControl;
    want13.subgroupSizeControl = have13.subgroupSizeControl;
    tail = nullptr;
    if (has_provoking && provoking.provokingVertexLast) {
        provoking.transformFeedbackPreservesProvokingVertex = VK_FALSE;
        names.push_back(VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME); chain(provoking); dev.features.provoking_vertex = true;
    }
    if (has_clip && clip.depthClipControl) { names.push_back(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME); chain(clip); dev.features.depth_clip_control = true; }
    if (has_lines && lines.bresenhamLines) {
        const VkBool32 bresenham = lines.bresenhamLines; void* const next = lines.pNext;
        lines = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT}; lines.bresenhamLines = bresenham; lines.pNext = next;
        names.push_back(VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME); chain(lines); dev.features.bresenham = true;
    }
    if (has_libraries && libraries.graphicsPipelineLibrary && !FindArg("-vulkan-no-libraries")) {
        names.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME); names.push_back(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME); chain(libraries); dev.features.pipeline_libraries = true;
    }
    if (has_paging && priorities.memoryPriority && pageable.pageableDeviceLocalMemory) {
        names.push_back(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME); names.push_back(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME); chain(priorities); chain(pageable); dev.features.memory_priority = true;
    }
    VkDeviceMemoryOverallocationCreateInfoAMD beyond = {VK_STRUCTURE_TYPE_DEVICE_MEMORY_OVERALLOCATION_CREATE_INFO_AMD}; beyond.overallocationBehavior = VK_MEMORY_OVERALLOCATION_BEHAVIOR_ALLOWED_AMD;
    if (Has(extensions,VK_AMD_MEMORY_OVERALLOCATION_BEHAVIOR_EXTENSION_NAME) && !FindArg("-vulkan-no-paging")) { names.push_back(VK_AMD_MEMORY_OVERALLOCATION_BEHAVIOR_EXTENSION_NAME); chain(beyond); }
    if (Has(extensions,VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) { names.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME); dev.features.memory_budget = true; }
    if (Has(extensions,VK_EXT_HDR_METADATA_EXTENSION_NAME)) { names.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME); dev.features.hdr_metadata = true; }
    if (Has(extensions,VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) { names.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME); dev.features.clocks = true; }
    if (FindArg("-vulkan-shader-info") && Has(extensions,VK_AMD_SHADER_INFO_EXTENSION_NAME)) names.push_back(VK_AMD_SHADER_INFO_EXTENSION_NAME);
    chain(want12); chain(want13); want.pNext = tail;
    dev.features.wide_lines = want.features.wideLines; dev.features.anisotropy = want.features.samplerAnisotropy; dev.features.sample_shading = true;

    const float priority = 1;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = dev.family; queue.queueCount = 1; queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = &want; info.queueCreateInfoCount = 1; info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = uint32_t(names.size()); info.ppEnabledExtensionNames = names.data();
    // What the device was made with, for the shaders to be marked with (see ModuleOf).
    dev.features.mark = 0; const auto mark = [](const void* data,size_t bytes) { for (const uint8_t* at = static_cast<const uint8_t*>(data); bytes--; ++at) dev.features.mark = (dev.features.mark^*at)*16777619u; };
    for (const char* name : names) mark(name,std::strlen(name));
    mark(&want.features,sizeof(want.features)); mark(&want12.samplerMirrorClampToEdge,sizeof(want12)-offsetof(VkPhysicalDeviceVulkan12Features,samplerMirrorClampToEdge)); mark(&want13.robustImageAccess,sizeof(want13)-offsetof(VkPhysicalDeviceVulkan13Features,robustImageAccess));
    static const uint32_t other = uint32_t(GetTickCount64())*2654435761u;
    if (FindArg("-vulkan-driver-anew")) dev.features.mark ^= other;   // as after a new driver: nothing it kept fits
    const VkResult result = vkCreateDevice(dev.physical,&info,nullptr,&dev.device);
    if (result != VK_SUCCESS) { why = std::string("the Vulkan device ")+NameOf(result); return false; }
    volkLoadDevice(dev.device);
    vkGetDeviceQueue(dev.device,dev.family,0,&dev.queue);

    dev.driver = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 properties = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2}; properties.pNext = &dev.driver;
    vkGetPhysicalDeviceProperties2(dev.physical,&properties);
    vkGetPhysicalDeviceMemoryProperties(dev.physical,&dev.memory);
    VkPhysicalDeviceVulkan13Properties properties13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES}; VkPhysicalDeviceVulkan11Properties properties11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES};
    properties13.pNext = &properties11; properties.pNext = &properties13; vkGetPhysicalDeviceProperties2(dev.physical,&properties);
    Log("subgroups of %u, from %u to %u, chosen in stages %x",properties11.subgroupSize,properties13.minSubgroupSize,properties13.maxSubgroupSize,properties13.requiredSubgroupSizeStages);
    VkDeviceSize video = 0,reachable = 0;
    for (uint32_t t = 0; t < dev.memory.memoryTypeCount; ++t) {
        const auto& type = dev.memory.memoryTypes[t]; const VkDeviceSize size = dev.memory.memoryHeaps[type.heapIndex].size;
        if (type.propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
            video = std::max(video,size);
            if (type.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) reachable = std::max(reachable,size);
        }
    }
    dev.features.mapped_video_memory = reachable && reachable*2 > video && !FindArg("-vulkan-staging");

    VmaVulkanFunctions functions = {}; functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr; functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo allocator = {}; VkDeviceSize most[VK_MAX_MEMORY_HEAPS];
    if (const int at = FindArg("-vulkan-memory")) {   // as on a card with so many megabytes
        for (uint32_t h = 0; h < VK_MAX_MEMORY_HEAPS; ++h) most[h] = dev.memory.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? VkDeviceSize(std::max(64,atoi(GameArgs[at+1])))<<20 : VK_WHOLE_SIZE;
        allocator.pHeapSizeLimit = most;
    }
    allocator.physicalDevice = dev.physical; allocator.device = dev.device; allocator.instance = dev.instance; allocator.vulkanApiVersion = VK_API_VERSION_1_3;
    allocator.pVulkanFunctions = &functions; allocator.flags = VMA_ALLOCATOR_CREATE_EXTERNALLY_SYNCHRONIZED_BIT|
        (dev.features.memory_budget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0)|(dev.features.memory_priority ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT : 0);
    allocator.preferredLargeHeapBlockSize = VkDeviceSize(64)<<20;
    if (vmaCreateAllocator(&allocator,&dev.allocator) != VK_SUCCESS) { why = "video memory could not be managed"; return false; }
    if (const int hold = FindArg("-vulkan-hold")) {   // for testing: so many MB of the card are taken and never used, as another program would
        int held = 0; const int wanted = GetArg(hold+1) ? std::atoi(GetArg(hold+1)) : 0;
        for (; held < wanted; held += 64) {
            VkMemoryAllocateInfo ask = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ask.allocationSize = VkDeviceSize(64)<<20; ask.memoryTypeIndex = 0; VkDeviceMemory memory;
            if (vkAllocateMemory(dev.device,&ask,nullptr,&memory) != VK_SUCCESS) break;
        }
        Log("holding %d MB of the card's memory",held);
    }
    VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO}; type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo semaphore = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; semaphore.pNext = &type;
    if (vkCreateSemaphore(dev.device,&semaphore,nullptr,&dev.timeline) != VK_SUCCESS) { why = "a timeline could not be made"; return false; }
    Log("card \"%s\" driver \"%s\" %s, Vulkan %u.%u.%u, %u MB of its own memory (%u MB within the processor's reach)",dev.properties.deviceName,dev.driver.driverName,dev.driver.driverInfo,
        VK_API_VERSION_MAJOR(dev.properties.apiVersion),VK_API_VERSION_MINOR(dev.properties.apiVersion),VK_API_VERSION_PATCH(dev.properties.apiVersion),
        unsigned(video>>20),unsigned(reachable>>20));
    return true;
}

// ---- frames ------------------------------------------------------------------------------------------------------------

void Poll() {
    if (dev.lost) { dev.finished = dev.submitted; return; }
    uint64_t value = 0;
    Check(vkGetSemaphoreCounterValue(dev.device,dev.timeline,&value),"reading the card's progress");
    if (value == UINT64_MAX) Check(VK_ERROR_DEVICE_LOST,"reading the card's progress");    // how a driver tells of a card that is gone
    if (value > dev.finished) dev.finished = std::min(value,dev.submitted);
}

bool WaitFor(uint64_t serial,uint64_t nanoseconds) {
    if (serial <= dev.finished || dev.lost) return true;
    VkSemaphoreWaitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wait.semaphoreCount = 1; wait.pSemaphores = &dev.timeline; wait.pValues = &serial;
    const double from = Clock();
    if (serial > handed.load()) {   // it has yet to be given to the card
        SendRecording(); const double most = nanoseconds == UINT64_MAX ? 1.e12 : double(nanoseconds)*1.e-6;
        const bool there = AwaitRecording([serial] { return handed.load() >= serial; },most); CheckRecording();
        if (!there) { counts.wait_ms += Clock()-from; return false; }
        if (nanoseconds != UINT64_MAX) nanoseconds -= std::min(nanoseconds,uint64_t((Clock()-from)*1.e6));
    }
    const VkResult result = vkWaitSemaphores(dev.device,&wait,nanoseconds);
    counts.wait_ms += Clock()-from;
    if (result == VK_TIMEOUT) return false;
    Check(result,"waiting for the card");
    dev.finished = std::max(dev.finished,serial);
    return true;
}
void WaitFor(uint64_t serial) { WaitFor(serial,UINT64_MAX); }

static void RunFinished() {   // in the order they were handed over
    for (;;) {
        Submission* next = nullptr;
        for (auto& one : dev.submissions) if (one.get() != dev.now && one->serial <= dev.finished && !one->after.empty() && (!next || one->serial < next->serial)) next = one.get();
        if (!next) return;
        const std::vector<std::function<void()>> after = std::move(next->after); next->after.clear();
        for (const auto& work : after) work();
    }
}

static Submission* Begin() {
    if (dev.now) return dev.now;
    Submission* free = nullptr;
    for (auto& one : dev.submissions) if (one->serial <= dev.finished) { free = one.get(); break; }
    if (!free && dev.submissions.size() >= 12) {
        uint64_t oldest = ~0ull;
        for (auto& one : dev.submissions) if (one->serial < oldest) { oldest = one->serial; free = one.get(); }
        WaitFor(oldest);
    }
    if (!free) {
        dev.submissions.emplace_back(new Submission); free = dev.submissions.back().get();
        VkCommandPoolCreateInfo pool = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pool.queueFamilyIndex = dev.family;
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        Check(vkCreateCommandPool(dev.device,&pool,nullptr,&free->pool),"making a command pool");
        VkCommandBufferAllocateInfo allocate = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = free->pool; allocate.commandBufferCount = 2;
        VkCommandBuffer made[2]; Check(vkAllocateCommandBuffers(dev.device,&allocate,made),"making command buffers");
        free->uploads = made[0]; free->main = made[1];
    }
    if (!free->after.empty()) RunFinished();
    free->serial = CurrentSerial(); free->open = true; free->uploads_open = false; free->anything = false;
    const VkCommandPool pool = free->pool; const VkCommandBuffer main = free->main;
    InOrder([pool,main] {
        Note(vkResetCommandPool(dev.device,pool,0),"clearing a command pool");
        VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Note(vkBeginCommandBuffer(main,&begin),"opening a command buffer");
    });
    dev.now = free;
    return free;
}

void AfterCurrent(std::function<void()> work) { Begin()->after.push_back(std::move(work)); }

VkCommandBuffer MainInPass() { Begin()->anything = true; return dev.now->main; }

VkCommandBuffer Uploads() {
    Submission* now = Begin();
    if (!now->uploads_open) {
        const VkCommandBuffer uploads = now->uploads;
        InOrder([uploads] {
            VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            Note(vkBeginCommandBuffer(uploads,&begin),"opening an upload buffer");
        });
        now->uploads_open = true;
    }
    return now->uploads;
}

static std::vector<VkImageMemoryBarrier2> image_barriers;
static VkMemoryBarrier2 memory_barrier; static bool memory_waiting = false;

struct Stamped { std::string label; };
static VkQueryPool pass_pool = VK_NULL_HANDLE; static int stamped_passes = 0;
static std::vector<Stamped> stamps; static VkQueryPool stamp_pool = VK_NULL_HANDLE; static uint64_t stamp_serial = 0;
bool Stamping() {
    static const int frame = FindArg("-vulkan-passes") ? atoi(GameArgs[FindArg("-vulkan-passes")+1]) : -1;
    return frame >= 0 && AutomatedCaptureFrameIndex() == frame;
}
void Stamp(const char* format,...) {   // names what was recorded since the last one
    if (!Stamping() || !dev.now) return;
    if (!stamp_pool) {
        VkQueryPoolCreateInfo info = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; info.queryType = VK_QUERY_TYPE_TIMESTAMP; info.queryCount = 4096;
        vkCreateQueryPool(dev.device,&info,nullptr,&stamp_pool); vkResetQueryPool(dev.device,stamp_pool,0,4096);
    }
    if (stamps.size() >= 4096) return;
    char text[512]; va_list list; va_start(list,format); std::vsnprintf(text,sizeof(text),format,list); va_end(list);
    vkCmdWriteTimestamp2(dev.now->main,VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,stamp_pool,uint32_t(stamps.size())); stamps.push_back({text}); stamp_serial = CurrentSerial();
}
void StampPass(bool begins) {   // counts what a pass has shaded
    if (!Stamping() || stamped_passes >= 512) return;
    if (!pass_pool) {
        VkQueryPoolCreateInfo info = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; info.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS; info.queryCount = 512;
        info.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT|VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
        if (vkCreateQueryPool(dev.device,&info,nullptr,&pass_pool) != VK_SUCCESS) return;
        vkResetQueryPool(dev.device,pass_pool,0,512);
    }
    if (begins) vkCmdBeginQuery(dev.now->main,pass_pool,uint32_t(stamped_passes),0); else vkCmdEndQuery(dev.now->main,pass_pool,uint32_t(stamped_passes++));
}
static void TellStamps() {
    if (stamps.empty() || Stamping()) return;
    WaitFor(stamp_serial); std::vector<uint64_t> times(stamps.size());
    vkGetQueryPoolResults(dev.device,stamp_pool,0,uint32_t(times.size()),times.size()*8,times.data(),8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT);
    std::vector<uint64_t> shaded(size_t(stamped_passes)*2+2);
    if (stamped_passes) vkGetQueryPoolResults(dev.device,pass_pool,0,uint32_t(stamped_passes),shaded.size()*8,shaded.data(),16,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT);
    for (size_t i = 1,pass = 0; i < stamps.size(); ++i) {
        std::string more; if (!stamps[i].label.compare(0,4,"PASS") && pass < size_t(stamped_passes)) { more = " triangles "+std::to_string(shaded[pass*2])+" pixels shaded "+std::to_string(shaded[pass*2+1]); ++pass; }
        Log("pass %4u %8.3f ms  %s%s",unsigned(i),double(times[i]-times[i-1])*dev.properties.limits.timestampPeriod*1e-6,stamps[i].label.c_str(),more.c_str());
    }
    stamps.clear();
}

static void RecordBarriers(VkCommandBuffer commands) {
    if (image_barriers.empty() && !memory_waiting) return;
    std::string said;
    if (Stamping()) {
        Stamp("(before barriers)");
        for (const auto& one : image_barriers) { char text[96]; std::snprintf(text,sizeof(text)," %d>%d %llx/%llx>%llx/%llx",one.oldLayout,one.newLayout,one.srcStageMask,one.srcAccessMask,one.dstStageMask,one.dstAccessMask); said += text; }
    }
    VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    info.imageMemoryBarrierCount = uint32_t(image_barriers.size()); info.pImageMemoryBarriers = image_barriers.data();
    if (memory_waiting) { info.memoryBarrierCount = 1; info.pMemoryBarriers = &memory_barrier; }
    vkCmdPipelineBarrier2(commands,&info);
    counts.barriers += image_barriers.size()+(memory_waiting ? 1 : 0);
    if (Stamping()) Stamp("BARRIERS %u%s:%s",unsigned(image_barriers.size()),memory_waiting ? "+memory" : "",said.c_str());
    image_barriers.clear(); memory_waiting = false;
}

bool BarriersWaiting() { return memory_waiting || !image_barriers.empty(); }

void FlushBarriers() {
    if (!BarriersWaiting()) return;
    if (InPass()) EndPass();
    RecordBarriers(MainInPass());
}

VkCommandBuffer Main() {
    FlushClears();
    if (InPass()) EndPass();
    FlushBarriers();
    return MainInPass();
}

static void ShelveRetired();

// A frame to be shown: what the recording thread needs for it. The window's images are asked for, drawn into and shown there, so
// that no wait for the screen holds up the next frame's thinking.
struct Show { VkImage from = VK_NULL_HANDLE; uint32_t width = 0,height = 0; };
struct Acquire { VkSemaphore semaphore; uint64_t serial; };
static std::deque<Acquire> acquires;              // that thread's: each is free again when the work that waited for it is done

static void HandOver(VkCommandBuffer uploads,VkCommandBuffer main,uint64_t serial,Show show) {
    uint32_t index = 0; VkSemaphore acquired = VK_NULL_HANDLE,ready = VK_NULL_HANDLE;
    if (show.from) {
        uint64_t reached = 0; vkGetSemaphoreCounterValue(dev.device,dev.timeline,&reached);
        Acquire one = {VK_NULL_HANDLE,0};
        if (!acquires.empty() && acquires.front().serial <= reached) { one = acquires.front(); acquires.pop_front(); }
        else { VkSemaphoreCreateInfo semaphore = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; Note(vkCreateSemaphore(dev.device,&semaphore,nullptr,&one.semaphore),"making a semaphore"); }
        const VkResult result = vkAcquireNextImageKHR(dev.device,dev.swapchain,UINT64_MAX,one.semaphore,VK_NULL_HANDLE,&index);
        if (result != VK_SUCCESS) stale = true;
        if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) { acquired = one.semaphore; ready = dev.present_ready[index]; one.serial = serial; acquires.push_back(one); }
        else {
            one.serial = 0; acquires.push_front(one);   // not shown, this one; the window is given new images at the next
            if (result != VK_ERROR_OUT_OF_DATE_KHR && result != VK_ERROR_SURFACE_LOST_KHR) Note(result,"asking for the window's next image");
        }
    }
    if (acquired) {
        const VkImage target = dev.swapchain_images[index];
        VkImageMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; barrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = target; barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; info.imageMemoryBarrierCount = 1; info.pImageMemoryBarriers = &barrier;
        DirectBarrier(main,&info);
        // The renderer's rows go upward, the window's downward.
        VkImageBlit blit = {}; blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        blit.srcOffsets[0] = {0,int32_t(show.height),0}; blit.srcOffsets[1] = {int32_t(show.width),0,1};
        blit.dstOffsets[1] = {int32_t(dev.swapchain_extent.width),int32_t(dev.swapchain_extent.height),1};
        DirectBlit(main,show.from,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,target,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,
            show.width == dev.swapchain_extent.width && show.height == dev.swapchain_extent.height ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; barrier.dstAccessMask = 0;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        DirectBarrier(main,&info);
    }
    VkCommandBufferSubmitInfo buffers_info[2]; uint32_t count = 0;
    if (uploads) {
        // Whatever was copied is ready for everything that follows.
        VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; info.memoryBarrierCount = 1; info.pMemoryBarriers = &barrier;
        DirectBarrier(uploads,&info);
        Note(vkEndCommandBuffer(uploads),"closing an upload buffer");
        buffers_info[count] = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}; buffers_info[count++].commandBuffer = uploads;
    }
    Note(vkEndCommandBuffer(main),"closing a command buffer");
    buffers_info[count] = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}; buffers_info[count++].commandBuffer = main;
    VkSemaphoreSubmitInfo waits = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO},signals[2];
    waits.semaphore = acquired; waits.stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    signals[0] = signals[1] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signals[0].semaphore = dev.timeline; signals[0].value = serial; signals[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    signals[1].semaphore = ready; signals[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.commandBufferInfoCount = count; submit.pCommandBufferInfos = buffers_info;
    submit.waitSemaphoreInfoCount = acquired ? 1 : 0; submit.pWaitSemaphoreInfos = &waits;
    submit.signalSemaphoreInfoCount = ready ? 2 : 1; submit.pSignalSemaphoreInfos = signals;
    Note(vkQueueSubmit2(dev.queue,1,&submit,VK_NULL_HANDLE),"handing work to the card");
    handed = serial; NoteProgress();
    if (!acquired) return;
    VkPresentInfoKHR present = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1; present.pWaitSemaphores = &ready; present.swapchainCount = 1; present.pSwapchains = &dev.swapchain; present.pImageIndices = &index;
    const VkResult result = vkQueuePresentKHR(dev.queue,&present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_SURFACE_LOST_KHR) stale = true;
    else Note(result,"showing an image");
}

static void Submit(const Show& show) {
    FlushClears();
    if (InPass()) EndPass();
    FlushBarriers(); CheckRecording();
    Submission* now = Begin();
    if (!now->anything && !now->uploads_open && !show.from && now->after.empty()) return;
    const VkCommandBuffer uploads = now->uploads_open ? now->uploads : VK_NULL_HANDLE,main = now->main; const uint64_t serial = now->serial;
    InOrder([uploads,main,serial,show] { HandOver(uploads,main,serial,show); }); SendRecording();
    now->open = false; dev.submitted = now->serial; dev.now = nullptr;
    ++counts.submissions;
    ForgetPass();
    Poll();
    RunFinished();
    ShelveRetired();
}
void Submit() { Submit(Show()); }

static bool Early() { static const bool early = !FindArg("-vulkan-late"); return early; }
void HandOverEarly() { if (Early() && dev.now && dev.now->anything) Submit(); }

// Called between passes: a card that has done all it was given gets what there is of the frame, once that is worth the handing over.
void FeedCard() {
    static uint64_t drawn = 0,serial = 0; constexpr uint64_t Worth = 100;
    if (!Early() || !dev.now || !dev.now->anything) return;
    if (serial != CurrentSerial()) { serial = CurrentSerial(); drawn = counts.draws; }
    if (counts.draws-drawn < Worth) return;
    if (dev.finished < dev.submitted) Poll();
    if (dev.finished >= dev.submitted) Submit();
}

// ---- buffers' memory ---------------------------------------------------------------------------------------------------

enum Store { StoreVideo,StoreReadback,StoreStaging,StoreCount };
constexpr int SizeShelves = 72;
static std::vector<Backing*> shelves[StoreCount][SizeShelves];
static std::vector<Backing*> retired;
static VkDeviceSize shelved_bytes = 0;

static int ShelfOf(VkDeviceSize size) {   // sizes go up by a half and a third in turn: 4K, 6K, 8K, 12K...
    int shelf = 0; VkDeviceSize room = 4096;
    while (room < size) { ++shelf; room = (VkDeviceSize(4096)<<(shelf/2)) + ((shelf & 1) ? (VkDeviceSize(2048)<<(shelf/2)) : 0); }
    return shelf;
}
static VkDeviceSize RoomOf(int shelf) { return (VkDeviceSize(4096)<<(shelf/2)) + ((shelf & 1) ? (VkDeviceSize(2048)<<(shelf/2)) : 0); }

static void DestroyBacking(Backing* backing) {
    for (const auto& view : backing->views) { ForgetSets(view.id); vkDestroyBufferView(dev.device,view.view,nullptr); }
    ForgetSets(backing->id);
    vmaDestroyBuffer(dev.allocator,backing->buffer,backing->allocation);
    delete backing;
}

// Memory has run out: what is kept to be used again is given up, and what has been let go but may still be in use is waited for.
static void ShelveRetired();
// Others' programs come and go, and Windows makes its page file longer when it must: it is tried again for some seconds before it is given up.
static bool MakeRoom(int tries) {
    if (tries > 30) return false;
    if (tries) Sleep(100);
    static int told = 0; if (told++ < 3) Log("video memory has run out: what is kept for later is given up (%u MB)",unsigned(shelved_bytes>>20));
    if (dev.lost) return false;
    WaitFor(dev.submitted); RunFinished(); ShelveRetired();
    for (auto& store : shelves) for (auto& shelf : store) { for (Backing* backing : shelf) DestroyBacking(backing); shelf.clear(); }
    shelved_bytes = 0;
    return true;
}

static Backing* Take(Store store,VkDeviceSize size) {
    const int shelf = ShelfOf(std::max<VkDeviceSize>(size,1));
    auto& ready = shelves[store][shelf];
    if (!ready.empty()) {
        Backing* const backing = ready.back(); ready.pop_back(); shelved_bytes -= backing->size;
        backing->written_by_card = false; backing->stored = backing->looked = 0;
        return backing;
    }
    Backing* backing = new Backing;
    backing->id = NewId(); backing->size = RoomOf(shelf); backing->shelf = int(store)*SizeShelves+shelf;
    VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; info.size = backing->size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (store == StoreVideo) info.usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    VmaAllocationCreateInfo how = {}; how.usage = store == StoreVideo ? VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE : VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    how.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT|(store == StoreReadback ? VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT : VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
    how.priority = 0.5f; if (store == StoreVideo) how.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationInfo got = {};
    VkResult result = vmaCreateBuffer(dev.allocator,&info,&how,&backing->buffer,&backing->allocation,&got);
    if (result < 0 && MakeRoom(0)) result = vmaCreateBuffer(dev.allocator,&info,&how,&backing->buffer,&backing->allocation,&got);
    if (result < 0 && store == StoreVideo) {   // no room within reach on the card: the processor's memory will do
        how.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        result = vmaCreateBuffer(dev.allocator,&info,&how,&backing->buffer,&backing->allocation,&got);
        for (int tries = 1; result < 0 && MakeRoom(tries); ++tries) result = vmaCreateBuffer(dev.allocator,&info,&how,&backing->buffer,&backing->allocation,&got);
    }
    Check(result,"making a buffer");
    backing->mapped = static_cast<uint8_t*>(got.pMappedData);
    return backing;
}

Backing* TakeBacking(VkDeviceSize size,bool,bool readback) { return Take(readback ? StoreReadback : StoreVideo,size); }

static void Shelve(Backing* backing) {
    shelves[backing->shelf/SizeShelves][backing->shelf%SizeShelves].push_back(backing); shelved_bytes += backing->size;
}

void ReleaseBacking(Backing*& backing) {
    if (!backing) return;
    if (backing->used <= dev.finished) Shelve(backing); else retired.push_back(backing);
    backing = nullptr;
}

static void ShelveRetired() {
    size_t kept = 0;
    for (Backing* backing : retired) if (backing->used <= dev.finished) Shelve(backing); else retired[kept++] = backing;
    retired.resize(kept);
    // What has lain unused for some hundreds of frames goes back to the card, when there is much of it.
    if (shelved_bytes > (VkDeviceSize(192)<<20) && dev.submitted%64 == 0)
        for (auto& store : shelves) for (auto& shelf : store) for (size_t i = 0; i < shelf.size();) {
            if (shelf[i]->used+600 < dev.finished) { shelved_bytes -= shelf[i]->size; DestroyBacking(shelf[i]); shelf[i] = shelf.back(); shelf.pop_back(); } else ++i;
        }
}

void TouchBacking(Backing* backing,bool main) { backing->used = CurrentSerial(); if (main) backing->used_in_main = CurrentSerial(); }

static Backing* ring = nullptr,*staging = nullptr;
static VkDeviceSize ring_at = 0,staging_at = 0;

static RingPlace Room(Backing*& block,VkDeviceSize& at,Store store,VkDeviceSize whole,VkDeviceSize size,VkDeviceSize alignment) {
    Begin();
    counts.ring_bytes += size;
    if (size > whole/4) {   // too large to share: one of its own
        Backing* own = Take(store,size);
        TouchBacking(own,true);
        RingPlace place = {own,0,own->mapped};
        ReleaseBacking(own);
        return place;
    }
    at = (at+alignment-1)/alignment*alignment;
    if (!block || at+size > block->size) {
        ReleaseBacking(block);
        block = Take(store,whole); at = 0;
    }
    TouchBacking(block,true);
    RingPlace place = {block,at,block->mapped+at};
    at += size;
    return place;
}
RingPlace RingRoom(VkDeviceSize size,VkDeviceSize alignment) {
    return Room(ring,ring_at,StoreVideo,2<<20,size,std::max(alignment,std::max<VkDeviceSize>(dev.properties.limits.minUniformBufferOffsetAlignment,64)));
}
RingPlace StagingRoom(VkDeviceSize size) { return Room(staging,staging_at,StoreStaging,16<<20,size,256); }

VkBufferView TexelView(Backing* backing,VkFormat format,VkDeviceSize offset,VkDeviceSize range,uint64_t& id) {
    for (const auto& view : backing->views) if (view.format == format && view.offset == offset && view.range == range) { id = view.id; return view.view; }
    if (backing->views.size() >= 12) {   // contents of ever new lengths: the oldest view goes, once nothing in flight reads it
        const VkBufferView old = backing->views.front().view; ForgetSets(backing->views.front().id);
        AfterCurrent([old] { vkDestroyBufferView(dev.device,old,nullptr); });
        backing->views.erase(backing->views.begin());
    }
    VkBufferViewCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    info.buffer = backing->buffer; info.format = format; info.offset = offset; info.range = range;
    Backing::View view = {format,offset,range,VK_NULL_HANDLE,NewId()};
    Check(vkCreateBufferView(dev.device,&info,nullptr,&view.view),"making a view of a buffer");
    backing->views.push_back(view);
    id = view.id;
    return view.view;
}

// ---- images ------------------------------------------------------------------------------------------------------------

Image* NewImage(const ImageDesc& desc) {
    Image* image = new Image;
    image->id = NewId(); image->type = desc.type; image->format = desc.format; image->width = desc.width; image->height = desc.height;
    image->depth = desc.depth; image->levels = desc.levels; image->layers = desc.layers; image->samples = desc.samples; image->usage = desc.usage;
    const FormatInfo* format = FormatOf(desc.format);
    image->aspects = format ? format->aspects : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = desc.type; info.format = desc.format; info.extent = {desc.width,desc.height,desc.depth};
    info.mipLevels = desc.levels; info.arrayLayers = desc.layers; info.samples = desc.samples; info.usage = desc.usage;
    if (desc.type == VK_IMAGE_TYPE_3D && (desc.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) info.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    VmaAllocationCreateInfo how = {}; how.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if ((desc.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) && uint64_t(desc.width)*desc.height > 256*256)
        { how.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT; how.priority = 1; } else how.priority = 0.5f;
    VkResult result = vmaCreateImage(dev.allocator,&info,&how,&image->image,&image->allocation,nullptr);
    for (int tries = 0; result < 0 && MakeRoom(tries); ++tries) result = vmaCreateImage(dev.allocator,&info,&how,&image->image,&image->allocation,nullptr);
    if (result < 0) Log("image %ux%ux%u levels %u layers %u samples %u format %d usage %x",desc.width,desc.height,desc.depth,desc.levels,desc.layers,desc.samples,desc.format,desc.usage);
    Check(result,"making an image");
    return image;
}

void ReleaseImage(Image*& image) {
    if (!image) return;
    ImageGoing(image);
    for (const auto& view : image->views) ForgetSets(view.id);
    // Barriers gathered for it but not recorded would name what is gone.
    for (size_t i = 0; i < image_barriers.size();) if (image_barriers[i].image == image->image) image_barriers.erase(image_barriers.begin()+i); else ++i;
    Image* const gone = image;
    const auto destroy = [gone] {
        for (const auto& view : gone->views) vkDestroyImageView(dev.device,view.view,nullptr);
        vmaDestroyImage(dev.allocator,gone->image,gone->allocation);
        delete gone;
    };
    if (gone->used <= dev.finished) destroy(); else AfterCurrent(destroy);
    image = nullptr;
}

ViewRef ViewOf(Image* image,VkImageViewType type,VkImageAspectFlags aspects,uint32_t level,uint32_t levels,uint32_t layer,uint32_t layers) {
    for (const auto& view : image->views)
        if (view.type == type && view.aspects == aspects && view.level == level && view.levels == levels && view.layer == layer && view.layers == layers) return {view.view,view.id};
    VkImageViewCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.image = image->image; info.viewType = type; info.format = image->format;
    info.subresourceRange = {aspects,level,levels,layer,layers};
    Image::View view = {type,aspects,level,levels,layer,layers,image->format,VK_NULL_HANDLE,NewId()};
    Check(vkCreateImageView(dev.device,&info,nullptr,&view.view),"making a view of an image");
    image->views.push_back(view);
    return {view.view,view.id};
}

constexpr VkAccessFlags2 WriteAccess = VK_ACCESS_2_SHADER_WRITE_BIT|VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|
    VK_ACCESS_2_TRANSFER_WRITE_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;

bool ReadyFor(const Image* image,VkImageLayout layout,VkPipelineStageFlags2 stages) {
    return image->layout == layout && (image->read_stages & stages) == stages;
}

void Use(Image* image,VkImageLayout layout,VkPipelineStageFlags2 stages,VkAccessFlags2 access,bool discard) {
    image->used = image->used_in_main = CurrentSerial();
    const bool writes = (access & WriteAccess) != 0;
    if (!writes && ReadyFor(image,layout,stages)) return;
    LayoutsMoved();
    VkImageMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = image->write_stages|(writes || image->layout != layout ? image->read_stages : 0); barrier.srcAccessMask = image->write_access;
    barrier.dstStageMask = stages; barrier.dstAccessMask = access;
    barrier.oldLayout = discard ? VK_IMAGE_LAYOUT_UNDEFINED : image->layout; barrier.newLayout = layout;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image->image; barrier.subresourceRange = {image->aspects,0,VK_REMAINING_MIP_LEVELS,0,VK_REMAINING_ARRAY_LAYERS};
    // Two uses gathered before either is recorded become one barrier: from the first's past to the second's use.
    bool joined = false;
    for (auto& waiting : image_barriers) if (waiting.image == image->image) {
        if (waiting.newLayout == layout && !writes) { waiting.dstStageMask |= stages; waiting.dstAccessMask |= access; }
        else { waiting.newLayout = layout; waiting.dstStageMask = stages; waiting.dstAccessMask = access; }
        joined = true;
    }
    if (!joined) image_barriers.push_back(barrier);
    if (writes) { image->write_stages = stages; image->write_access = access & WriteAccess; image->read_stages = 0; }
    else if (image->layout != layout) { image->write_stages = stages; image->write_access = 0; image->read_stages = stages; }
    else image->read_stages |= stages;
    image->layout = layout;
}

// Passes that draw into parts of an image no earlier one has drawn into since it became a target need not wait for each other.
void UseTarget(Image* image,VkImageLayout layout,VkPipelineStageFlags2 stages,VkAccessFlags2 access,int level,int layer) {
    const uint32_t part = uint32_t(level)<<16|uint32_t(layer);
    if (image->layout == layout && image->write_access == (access & WriteAccess) && !image->read_stages && !image->drawn.empty()) {
        if (std::find(image->drawn.begin(),image->drawn.end(),part) == image->drawn.end()) { image->used = image->used_in_main = CurrentSerial(); image->drawn.push_back(part); return; }
    }
    Use(image,layout,stages,access); image->drawn.assign(1,part);
}
// What shaders write to images they do in no order, one draw or dispatch against another, until the renderer asks for a memory barrier.
uint64_t ordered = 1;
void UseStorage(Image* image,VkPipelineStageFlags2 stages,bool written) {
    if (image->layout == VK_IMAGE_LAYOUT_GENERAL && image->stored == ordered && image->write_stages == stages && written) { image->used = image->used_in_main = CurrentSerial(); return; }
    Use(image,VK_IMAGE_LAYOUT_GENERAL,stages,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|(written ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : 0));
    image->stored = written ? ordered : 0;
}

// The same for buffers. A memory barrier the renderer asks for is made only when something that was written before it is about to be
// used: until then whatever does not touch that goes on beside the writing.
static uint64_t settled = 0; static VkPipelineStageFlags2 storing_stages = 0;
bool WritesUnsettled() { return storing_stages != 0; }
void UseBuffer(Backing* backing,VkPipelineStageFlags2 stages,bool written) {
    const auto open = [](uint64_t when) { return when && when < ordered && when >= settled; };
    if (open(backing->stored) || (written && open(backing->looked))) {
        constexpr VkPipelineStageFlags2 shaders = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        MemoryBarrierNow(open(backing->stored) ? storing_stages : shaders,VK_ACCESS_2_SHADER_WRITE_BIT,shaders,VK_ACCESS_2_SHADER_READ_BIT|VK_ACCESS_2_SHADER_WRITE_BIT|VK_ACCESS_2_UNIFORM_READ_BIT);
        settled = ordered; storing_stages = 0;
    }
    if (written) { backing->stored = ordered; storing_stages |= stages; } else backing->looked = ordered;
}

void MemoryBarrierNow(VkPipelineStageFlags2 from,VkAccessFlags2 from_access,VkPipelineStageFlags2 to,VkAccessFlags2 to_access) {
    if (!memory_waiting) { memory_barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2}; memory_waiting = true; }
    memory_barrier.srcStageMask |= from; memory_barrier.srcAccessMask |= from_access; memory_barrier.dstStageMask |= to; memory_barrier.dstAccessMask |= to_access;
}

void ReadImage(Image* image,VkImageAspectFlags aspect,uint32_t level,uint32_t layer,uint32_t layers,VkOffset3D at,VkExtent3D size,std::vector<uint8_t>& into) {
    const FormatInfo* format = FormatOf(image->format);
    const size_t bytes = size_t(size.width)*size.height*size.depth*layers*(aspect == VK_IMAGE_ASPECT_DEPTH_BIT ? 4 : format->bytes);
    Backing* back = Take(StoreReadback,bytes);
    // Another copy may have gone here before. It was waited for, but only the processor was told that it is to be seen.
    MemoryBarrierNow(VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
    Use(image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
    const VkCommandBuffer commands = Main();
    VkBufferImageCopy region = {}; region.imageSubresource = {aspect,level,layer,layers}; region.imageOffset = at; region.imageExtent = size;
    vkCmdCopyImageToBuffer(commands,image->image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,back->buffer,1,&region);
    VkMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT; barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; info.memoryBarrierCount = 1; info.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(commands,&info);
    TouchBacking(back,true);
    Submit(); WaitFor(dev.submitted);
    vmaInvalidateAllocation(dev.allocator,back->allocation,0,bytes);
    into.resize(bytes); std::memcpy(into.data(),back->mapped,bytes);
    ReleaseBacking(back);
}

// ---- the window --------------------------------------------------------------------------------------------------------

static void DropSwapchain() {
    for (VkSemaphore one : dev.present_ready) vkDestroySemaphore(dev.device,one,nullptr);
    dev.present_ready.clear(); dev.swapchain_images.clear();
}

static bool ShowsMore(const VkSurfaceFormatKHR& one) {
    return one.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT && (one.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || one.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32);
}
static std::vector<VkSurfaceFormatKHR> WindowFormats() {
    uint32_t count = 0; vkGetPhysicalDeviceSurfaceFormatsKHR(dev.physical,dev.surface,&count,nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count); vkGetPhysicalDeviceSurfaceFormatsKHR(dev.physical,dev.surface,&count,formats.data());
    formats.resize(count); return formats;
}
// The screen fits what it is sent to what it can show by these.
static void TellScreen() {
    dev.hdr.told = true;
    if (!dev.hdr.on || !dev.features.hdr_metadata || !dev.swapchain || (dev.swapchain_space != VK_COLOR_SPACE_HDR10_ST2084_EXT && !dev.hdr.pretend)) return;
    VkHdrMetadataEXT about = {VK_STRUCTURE_TYPE_HDR_METADATA_EXT};
    about.displayPrimaryRed = {.708f,.292f}; about.displayPrimaryGreen = {.170f,.797f}; about.displayPrimaryBlue = {.131f,.046f}; about.whitePoint = {.3127f,.3290f};
    about.maxLuminance = about.maxContentLightLevel = dev.hdr.peak; about.minLuminance = 0; about.maxFrameAverageLightLevel = dev.hdr.white;
    vkSetHdrMetadataEXT(dev.device,1,&dev.swapchain,&about);
}

static bool MakeSwapchain() {
    VkSurfaceCapabilitiesKHR can;
    VkResult result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(dev.physical,dev.surface,&can);
    if (result == VK_ERROR_SURFACE_LOST_KHR) {
        // The window has been given another surface of its own: ours is made again.
        vkDeviceWaitIdle(dev.device);
        if (dev.swapchain) { vkDestroySwapchainKHR(dev.device,dev.swapchain,nullptr); dev.swapchain = VK_NULL_HANDLE; DropSwapchain(); }
        vkDestroySurfaceKHR(dev.instance,dev.surface,nullptr);
        VkWin32SurfaceCreateInfoKHR surface = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR}; surface.hinstance = GetModuleHandle(nullptr); surface.hwnd = dev.window;
        Check(vkCreateWin32SurfaceKHR(dev.instance,&surface,nullptr,&dev.surface),"making the window's surface again");
        result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(dev.physical,dev.surface,&can);
    }
    Check(result,"asking after the window");
    if (!can.currentExtent.width || !can.currentExtent.height) return false;   // minimised: nothing to show in
    uint32_t count = 0; const auto formats = WindowFormats();
    VkSurfaceFormatKHR format = formats.empty() ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM,VK_COLOR_SPACE_SRGB_NONLINEAR_KHR} : formats[0];
    for (const auto& one : formats) if ((one.format == VK_FORMAT_B8G8R8A8_UNORM || one.format == VK_FORMAT_R8G8B8A8_UNORM) && one.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { format = one; break; }
    size_t more = 0; for (const auto& one : formats) more += ShowsMore(one) ? 1 : 0;
    if (dev.hdr.on) for (const auto& one : formats) if (ShowsMore(one)) { format = one; break; }
    if (dev.hdr.on && !more && !dev.hdr.pretend) dev.hdr.on = false;   // no longer to be had: the renderer asks before its next picture, and is told
    vkGetPhysicalDeviceSurfacePresentModesKHR(dev.physical,dev.surface,&count,nullptr);
    std::vector<VkPresentModeKHR> modes(count); vkGetPhysicalDeviceSurfacePresentModesKHR(dev.physical,dev.surface,&count,modes.data());
    const auto offers = [&](VkPresentModeKHR mode) { return std::find(modes.begin(),modes.end(),mode) != modes.end(); };
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (dev.swap_interval == 0) mode = offers(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR : offers(VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR : mode;
    else if (dev.swap_interval < 0 && offers(VK_PRESENT_MODE_FIFO_RELAXED_KHR)) mode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    VkSwapchainCreateInfoKHR info = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = dev.surface; info.minImageCount = std::max(3u,can.minImageCount); if (can.maxImageCount) info.minImageCount = std::min(info.minImageCount,can.maxImageCount);
    info.imageFormat = format.format; info.imageColorSpace = format.colorSpace; info.imageExtent = can.currentExtent; info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT|(can.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    info.preTransform = can.currentTransform; info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR; info.presentMode = mode; info.clipped = VK_TRUE;
    info.oldSwapchain = dev.swapchain;
    VkSwapchainKHR made = VK_NULL_HANDLE;
    result = vkCreateSwapchainKHR(dev.device,&info,nullptr,&made);
    if (result == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR || result == VK_ERROR_SURFACE_LOST_KHR || result == VK_ERROR_INITIALIZATION_FAILED) {
        static int said = 0; if (said++ < 4) Log("the window could not be given images (%d); it is tried again at the next frame",int(result));
        if (dev.swapchain) { vkDeviceWaitIdle(dev.device); vkDestroySwapchainKHR(dev.device,dev.swapchain,nullptr); dev.swapchain = VK_NULL_HANDLE; DropSwapchain(); }
        return false;
    }
    Check(result,"making the window's images");
    if (dev.swapchain) { vkDeviceWaitIdle(dev.device); vkDestroySwapchainKHR(dev.device,dev.swapchain,nullptr); }
    DropSwapchain();
    dev.swapchain = made; dev.swapchain_format = format.format; dev.swapchain_space = format.colorSpace; dev.swapchain_extent = can.currentExtent;
    vkGetSwapchainImagesKHR(dev.device,made,&count,nullptr); dev.swapchain_images.resize(count); vkGetSwapchainImagesKHR(dev.device,made,&count,dev.swapchain_images.data());
    VkSemaphoreCreateInfo semaphore = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    dev.present_ready.resize(count);
    for (auto& one : dev.present_ready) Check(vkCreateSemaphore(dev.device,&semaphore,nullptr,&one),"making a semaphore");
    stale = false; TellScreen();
    Log("window images %ux%u, %u of them, format %d, colours %d (%d of %d kinds show more than white), mode %s",can.currentExtent.width,can.currentExtent.height,count,int(format.format),int(format.colorSpace),int(more),int(formats.size()),
        mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : mode == VK_PRESENT_MODE_FIFO_KHR ? "fifo" : "fifo relaxed");
    return true;
}

static void Present() {
    static const int lost_at = FindArg("-vulkan-lose") ? atoi(GameArgs[FindArg("-vulkan-lose")+1]) : -1;
    if (lost_at >= 0 && int(dev.presented) == lost_at) Check(VK_ERROR_DEVICE_LOST,"asked to lose the card here");
    FlushClears();
    if (InPass()) EndPass();
    RECT client = {}; GetClientRect(dev.window,&client);
    const uint32_t width = uint32_t(std::max<LONG>(0,client.right)),height = uint32_t(std::max<LONG>(0,client.bottom));
    if (!width || !height) { Submit(); FitWindowBuffer(); return; }   // minimised
    if (dev.swapchain && (width != dev.swapchain_extent.width || height != dev.swapchain_extent.height)) stale = true;
    if (stale || !dev.swapchain) { FinishRecording(); CheckRecording(); if (!MakeSwapchain()) { Submit(); FitWindowBuffer(); return; } }
    if (!dev.hdr.told) { FinishRecording(); TellScreen(); }
    Image* const source = WindowBuffer()->colors[0].renderbuffer->image;
    Use(source,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
    Show show; show.from = source->image; show.width = source->width; show.height = source->height; Submit(show);
    ++dev.presented; TidySets(); TellStamps();
    FitWindowBuffer();
    static const bool telling = FindArg("-vulkan-counts") != 0;
    if (telling && dev.presented%100 == 0) {
        static Counts last = {};
        Log("over 100 frames: draws %llu passes %llu barriers %llu new sets %llu new pipelines %llu (%.1f ms) submissions %llu uploads %llu (%llu in the drawing, %.1f MB) ring %.1f MB waited %.1f ms",
            counts.draws-last.draws,counts.passes-last.passes,counts.barriers-last.barriers,counts.sets-last.sets,counts.pipelines-last.pipelines,counts.pipeline_ms-last.pipeline_ms,
            counts.submissions-last.submissions,counts.uploads-last.uploads,counts.main_uploads-last.main_uploads,double(counts.upload_bytes-last.upload_bytes)/1048576,
            double(counts.ring_bytes-last.ring_bytes)/1048576,counts.wait_ms-last.wait_ms);
        last = counts;
    }
}

bool SetHdr(bool on,float white,float peak,bool pretend) {
    if (on && !pretend) {
        bool offered = false; for (const auto& one : WindowFormats()) offered = offered || ShowsMore(one);
        if (!offered) { if (dev.hdr.on) SetHdr(false,0,0,false); return false; }
    }
    if (on != dev.hdr.on) stale = true;
    dev.hdr.on = on; dev.hdr.pretend = pretend; dev.hdr.white = white; dev.hdr.peak = peak; dev.hdr.told = false;
    FitWindowBuffer();
    return true;
}

// ---- stopping ----------------------------------------------------------------------------------------------------------

void DestroyDevice() {
    if (dev.device) {
        if (dev.now) Submit();
        StopRecording(); vkDeviceWaitIdle(dev.device);
        dev.finished = dev.submitted;
        RunFinished();
        for (auto& one : dev.submissions) vkDestroyCommandPool(dev.device,one->pool,nullptr);
        dev.submissions.clear(); dev.now = nullptr;
        image_barriers.clear(); memory_waiting = false; stamps.clear();
        if (stamp_pool) { vkDestroyQueryPool(dev.device,stamp_pool,nullptr); stamp_pool = VK_NULL_HANDLE; }
        if (pass_pool) { vkDestroyQueryPool(dev.device,pass_pool,nullptr); pass_pool = VK_NULL_HANDLE; }
        ReleaseBacking(ring); ReleaseBacking(staging); ring_at = staging_at = 0;
        ShelveRetired();
        for (auto& store : shelves) for (auto& shelf : store) { for (Backing* backing : shelf) DestroyBacking(backing); shelf.clear(); }
        for (Backing* backing : retired) DestroyBacking(backing);
        retired.clear(); shelved_bytes = 0;
        if (dev.swapchain) vkDestroySwapchainKHR(dev.device,dev.swapchain,nullptr);
        DropSwapchain();
        for (const auto& one : acquires) vkDestroySemaphore(dev.device,one.semaphore,nullptr);
        acquires.clear(); handed = 0; stale = true; trouble = 0;
        if (dev.timeline) vkDestroySemaphore(dev.device,dev.timeline,nullptr);
        if (dev.allocator) vmaDestroyAllocator(dev.allocator);
        vkDestroyDevice(dev.device,nullptr);
    }
    if (dev.surface) vkDestroySurfaceKHR(dev.instance,dev.surface,nullptr);
    if (dev.messenger) vkDestroyDebugUtilsMessengerEXT(dev.instance,dev.messenger,nullptr);
    if (dev.instance) vkDestroyInstance(dev.instance,nullptr);
    dev = Device();
}

}

using namespace vkd;

// The game has ended itself in the middle of things, with an error to tell most often. Its own threads are let go before what they work
// on is taken away, and whatever is still to be tidied by others finds a renderer that does nothing: the message is what must be seen.
static void Abandon() {
    if (!running) return;
    running = false; dev.lost = true;
    LeaveRecording(); LeaveWork(); AnswerNothing();
}

bool VK_Start(void* window,char* why,size_t why_bytes) {
    std::string reason;
    static const int asked_for = std::atexit(Abandon); (void)asked_for;
    if (!CreateDevice(static_cast<HWND>(window),reason)) {
        Log("not used: %s",reason.c_str());
        if (why && why_bytes) std::snprintf(why,why_bytes,"%s",reason.c_str());
        DestroyDevice();
        return false;
    }
    StartRecording();
    OpenCaches(); vkd::InitObjects(); vkd::InitDraw();
    running = true;
    return true;
}

void VK_Stop(bool for_good) {
    if (!running) return;
    running = false;
    if (dev.now && !dev.lost) Submit();
    FinishRecording();
    if (!dev.lost) vkDeviceWaitIdle(dev.device);
    dev.finished = dev.submitted; RunFinished();
    // Begun anew at once, it asks for the same again: what is being made is waited for then, and kept.
    if (for_good) SaveCaches();
    const auto began = std::chrono::steady_clock::now(); const bool over = EndWork(for_good ? 300 : INFINITE);
    if (!for_good) { Log("closed to be begun anew, after %.0f ms for the driver to end its work",std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count()); SaveCaches(); }
    if (!over) {   // the driver is at its long work: the system takes everything back when the game is gone
        Log("left with the driver still making pipelines"); if (dev.validating) Log("validation errors %u",validation_errors);
        LeaveRecording(); LeaveWork(); AnswerNothing(); dev.lost = true;
        return;
    }
    ClosePrograms(); CloseDraw(); CloseObjects(); CloseCaches();
    if (dev.validating) Log("validation errors %u",validation_errors);
    DestroyDevice();
}

bool VK_Active() { return running; }
void VK_Present() { Present(); }
bool VK_SetHdr(bool on,float white,float peak,bool pretend) { return SetHdr(on,white,peak,pretend); }
bool VK_HdrIsOn() { return running && dev.hdr.on; }
int GLAD_API_PTR VK_SetSwapInterval(int interval) {
    if (interval != dev.swap_interval) { dev.swap_interval = interval; stale = true; }
    return 1;
}
int GLAD_API_PTR VK_SwapInterval() { return dev.swap_interval; }
