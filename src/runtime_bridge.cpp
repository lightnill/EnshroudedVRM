#include "avatar_load_diagnostics.hpp"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#if defined(_MSC_VER)
#include <vulkan/vulkan_core.h>
// MSVC requires the export on the first declaration, before project headers
// can include vk_layer.h's prototype (also present under VK_NO_PROTOTYPES).
struct VkNegotiateLayerInterface;
extern "C" __declspec(dllexport) VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface*);
#endif
#include "runtime_log.hpp"
#include "native_player_light.hpp"
#include "gpu_probe.hpp"
#include "graphics_state.hpp"
#include "avatar_renderer.hpp"
#include "avatar_runtime.hpp"
#include "standalone_startup.hpp"
#include "avatar_device_request.hpp"
#include "device_features.hpp"
#include "native_mtoon_shade_features.hpp"
#include "deferred_runtime.hpp"
#include "native_backend.hpp"
#include "native_clip_pipelines.hpp"
#include "native_buffer_memory.hpp"
#include "native_image_memory.hpp"
#include "voice_inputs.hpp"
#include "remote_voice_render.hpp"
#include "mod_settings_service.hpp"
#include "native_preview_handoff.hpp"
#include "mod_overlay.hpp"
#include "queue_dispatch.hpp"
#include "runtime_hook_timing.hpp"
#include "device_dispatch_cache.hpp"
#include "debug_report_sources.hpp"
#include "debug_report_service.hpp"
#ifdef EVRM_DEV_HELPER
#include "dev_helper_input.hpp"
#include "dev_helper_state.hpp"
#include "dev_helper_renderer.hpp"
#include "dev_resource_signature.hpp"
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <map>
#include <vector>
#include <sstream>

#define EVRM_EXPORT extern "C" __declspec(dllexport)
EVRM_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char*);
EVRM_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice, const char*);
EVRM_EXPORT PFN_vkVoidFunction VKAPI_CALL evrmGetPhysicalDeviceProcAddr(VkInstance, const char*);
EVRM_EXPORT VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance*);
EVRM_EXPORT void VKAPI_CALL vkDestroyInstance(VkInstance, const VkAllocationCallbacks*);
EVRM_EXPORT VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice, const VkDeviceCreateInfo*, const VkAllocationCallbacks*, VkDevice*);
EVRM_EXPORT void VKAPI_CALL vkDestroyDevice(VkDevice, const VkAllocationCallbacks*);
EVRM_EXPORT VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue, const VkPresentInfoKHR*);
EVRM_EXPORT VkResult VKAPI_CALL vkCreateWin32SurfaceKHR(VkInstance,const VkWin32SurfaceCreateInfoKHR*,const VkAllocationCallbacks*,VkSurfaceKHR*);
EVRM_EXPORT void VKAPI_CALL vkDestroySurfaceKHR(VkInstance,VkSurfaceKHR,const VkAllocationCallbacks*);

namespace {
struct InstanceState {
    VkInstance handle{};
    PFN_vkGetInstanceProcAddr get_proc{};
    PFN_GetPhysicalDeviceProcAddr get_physical_proc{};
    PFN_vkDestroyInstance destroy{};
    uint32_t api_version = VK_API_VERSION_1_0;
    bool active=false;
    std::atomic<bool> unhooked_command_resolved{false};
    std::atomic<bool> unhooked_command_logged{false};
    std::mutex surface_mutex;
    std::unordered_map<VkSurfaceKHR,HWND> surfaces;
};
struct DeviceState {
    VkDevice handle{};
    PFN_vkGetDeviceProcAddr get_proc{};
    evrm::DeviceDispatchCache dispatch_cache;
    PFN_vkDestroyDevice destroy{};
    PFN_vkQueuePresentKHR present{};
    std::shared_ptr<InstanceState> parent;
    std::atomic<uint64_t> frame_count{0};
    bool remove_player_light=false;
    std::atomic<bool> player_light_noticed{false};
    std::atomic<bool> unhooked_command_logged{false};
    evrm::RuntimeHookTiming hook_timing;
    evrm::DebugReportGpuInfo report_gpu;
    std::shared_ptr<evrm::GpuProbe> probe;
    std::shared_ptr<evrm::GraphicsState> graphics;
    std::shared_ptr<evrm::AvatarRenderer> avatar;
    std::shared_ptr<evrm::DeferredRenderingRuntime> deferred;
    std::shared_ptr<evrm::NativeBackend> native;
    std::shared_ptr<evrm::ModOverlay> overlay;
    std::array<VkQueueFlags, 64> deferred_family_flags{};
    std::atomic<uint64_t> deferred_releases{0};
    std::atomic<uint32_t> native_layout_notices{0},native_pipeline_layout_notices{0};
    std::mutex present_timing_mutex;
    double driver_present_ms=0,driver_present_max_ms=0;
    unsigned driver_present_samples=0;
    std::mutex queue_table_mutex;
    std::map<VkQueue, std::shared_ptr<std::recursive_mutex>> queue_mutexes;
    std::map<VkQueue,std::uint32_t> queue_families;
};
std::mutex state_mutex;
void initialize_device_dispatch(DeviceState&)noexcept;
std::unordered_map<void*, std::shared_ptr<InstanceState>> instances;
std::unordered_map<void*, std::shared_ptr<DeviceState>> devices;

template<class Handle> void* dispatch_key(Handle handle) {
    return handle ? *reinterpret_cast<void**>(handle) : nullptr;
}
template<class Handle> std::shared_ptr<InstanceState> instance_state(Handle handle) {
    std::lock_guard<std::mutex> guard(state_mutex);
    const auto found = instances.find(dispatch_key(handle));
    return found == instances.end() ? nullptr : found->second;
}
template<class Handle> std::shared_ptr<DeviceState> device_state(Handle handle) {
    evrm::RuntimeHookSample timing(evrm::RuntimeHookKind::StateLookup);
    std::shared_ptr<DeviceState> result;
    {
        std::lock_guard<std::mutex> guard(state_mutex);
        const auto found=devices.find(dispatch_key(handle));
        if(found!=devices.end())result=found->second;
    }
    timing.attach(result?&result->hook_timing:nullptr);timing.finish();return result;
}
template<class Chain> Chain* find_link(const void* next, VkStructureType type) {
    auto current = static_cast<const VkBaseInStructure*>(next);
    while (current) {
        if (current->sType == type) {
            auto chain = reinterpret_cast<const Chain*>(current);
            if (chain->function == VK_LAYER_LINK_INFO) return const_cast<Chain*>(chain);
        }
        current = current->pNext;
    }
    return nullptr;
}
template<class Function> PFN_vkVoidFunction as_proc(Function function) {
    return reinterpret_cast<PFN_vkVoidFunction>(function);
}
template<class Function> Function device_proc(const std::shared_ptr<DeviceState>& state, const char* name) {
    evrm::RuntimeHookSample timing(evrm::RuntimeHookKind::ProcLookup,state?&state->hook_timing:nullptr);
    return state ? reinterpret_cast<Function>(state->dispatch_cache.lookup(state->handle,state->get_proc,name)) : nullptr;
}
template<class Function> void observe(const std::shared_ptr<DeviceState>& state, Function function) noexcept {
    if (!state || !state->probe) return;
    evrm::RuntimeHookSample timing(evrm::RuntimeHookKind::Probe,&state->hook_timing);
    try { function(*state->probe); }
    catch (...) { evrm::log_event("probe.observation.failed"); }
}
PFN_vkSetDeviceLoaderData device_loader_callback(const void* next) {
    auto current = static_cast<const VkBaseInStructure*>(next);
    while (current) {
        if (current->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) {
            const auto chain = reinterpret_cast<const VkLayerDeviceCreateInfo*>(current);
            if (chain->function == VK_LOADER_DATA_CALLBACK) return chain->u.pfnSetDeviceLoaderData;
        }
        current = current->pNext;
    }
    return nullptr;
}
template<class Function> void observe_graphics(const std::shared_ptr<DeviceState>& state, Function function) noexcept {
    if (!state || !state->graphics) return;
    evrm::RuntimeHookSample timing(evrm::RuntimeHookKind::Graphics,&state->hook_timing);
    try { function(*state->graphics); }
    catch (...) { evrm::log_event("graphics.observation.failed"); }
}
template<class Function> void observe_native(const std::shared_ptr<DeviceState>& state, Function function) noexcept {
    if (!state || !state->native) return;
    evrm::RuntimeHookSample timing(evrm::RuntimeHookKind::NativeState,&state->hook_timing);
    try { function(state->native->state()); }
    catch (...) { evrm::log_event("native-additive.observation.failed"); }
}
template<class Function> decltype(auto) timed_native(const std::shared_ptr<DeviceState>& state,
    evrm::RuntimeHookKind kind,Function function) {
    evrm::RuntimeHookSample timing(kind,&state->hook_timing);return function(*state->native);
}
// This proof moves only independent binding commands before the single exact
// native BeginRendering. It inserts no private work and suppresses no draws.
void native_before_command(const std::shared_ptr<DeviceState>& state, VkCommandBuffer command,
                           evrm::DeferredRenderingCommand kind = evrm::DeferredRenderingCommand::other,
                           bool taint = false,const char* trigger=nullptr) noexcept {
    if (!state) return;
    evrm::RuntimeHookSample timing(evrm::RuntimeHookKind::BeforeCommand,&state->hook_timing);
    if (taint && state->native) state->native->scope_unsupported(command);
    if (!state->deferred) return;
    const auto released = state->deferred->before(command, kind, taint);
    if (!released) return;
    const auto view = released->release.begin.call_view();
    if (state->native) state->native->before_rendering(command, view,trigger);
    released->begin(released->command, &view);
    const auto count = ++state->deferred_releases;
    if (count == 1) evrm::log_event("deferred-rendering.first-release native-begin-once; no private preparation");
}
void native_before_forwarded_command(const std::shared_ptr<DeviceState>& state, VkCommandBuffer command,
                                     const struct ForwardedCommand& forwarded,bool root_observed=false) noexcept;
// Every caller names its own command with a string literal, so what the name
// decides is fixed for that call site. The answers come from the same
// functions as before; they are asked once per call site, not on every call.
struct ForwardedCommand {
    const char* name=nullptr;
    bool unobserved=false,independent_state=false,scope_sensitive=false,clears_attachments=false,draws=false;
};
// Accepts a character array only, so a call site cannot pass a pointer whose
// text could differ between calls.
struct ForwardedCall {
    const char* name;bool root_observed;
    template<std::size_t N> constexpr ForwardedCall(const char(&text)[N],bool root=false) noexcept:name(text),root_observed(root){}
};
ForwardedCommand forwarded_command(const char* name) noexcept {
    ForwardedCommand value;value.name=name;
    value.unobserved=evrm::native_state_command_unobserved(name);
    value.independent_state=evrm::rendering_independent_state(name);
    value.scope_sensitive=evrm::rendering_scope_sensitive(name);
    value.clears_attachments=name&&!std::strcmp(name,"vkCmdClearAttachments");
    value.draws=name&&std::strncmp(name,"vkCmdDraw",9)==0;
    return value;
}
void native_before_forwarded_command(const std::shared_ptr<DeviceState>& state, VkCommandBuffer command,
                                     const ForwardedCommand& forwarded,bool root_observed) noexcept {
    const auto name=forwarded.name;
    observe_native(state,[&](evrm::NativeState& native){native.raster_unobserved(command,name);
        if(!root_observed)native.compute_root_unobserved(command,name);});
    if(state && state->native && forwarded.unobserved)state->native->scope_unsupported(command,name);
    const auto kind = forwarded.independent_state
        ? evrm::DeferredRenderingCommand::independent_state : evrm::DeferredRenderingCommand::other;
    native_before_command(state, command, kind,
                          forwarded.scope_sensitive,name);
    if(state&&state->native&&forwarded.clears_attachments)state->native->before_attachment_clear(command);
    if(state&&state->native&&forwarded.draws)state->native->uncovered_draw(command,name);
}
#define native_before_forwarded_command(state,command,...) \
    (native_before_forwarded_command)(state,command, \
        []()noexcept->const ForwardedCommand&{static const ForwardedCommand known=forwarded_command(ForwardedCall{__VA_ARGS__}.name);return known;}(), \
        ForwardedCall{__VA_ARGS__}.root_observed)
void native_after_forwarded_command(const std::shared_ptr<DeviceState>& state,VkCommandBuffer command,const char* name) noexcept {
#ifdef EVRM_DEV_HELPER
    if(name&&std::strncmp(name,"vkCmdDraw",9)==0)evrm::dev_helper_record_command(command,false);
    else if(name&&std::strncmp(name,"vkCmdDispatch",13)==0)evrm::dev_helper_record_command(command,true);
#endif
    if(state&&state->native&&name&&std::strncmp(name,"vkCmdDraw",9)==0)
        timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.after_native_draw(command);});
}
inline std::uint64_t current_thread_id() noexcept {
    return static_cast<std::uint64_t>(GetCurrentThreadId());
}
void unhooked_device_command_resolved(const std::shared_ptr<DeviceState>& state, const char* name, const char* source) noexcept {
    if (!state || !state->deferred) return;
    const auto releases = state->deferred->disable_deferral(current_thread_id());
    for (const auto& released : releases) {
        const auto view = released.release.begin.call_view();
        if (state->native) state->native->before_rendering(released.command, view, name);
        released.begin(released.command, &view);
        ++state->deferred_releases;
    }
    if (!state->unhooked_command_logged.exchange(true, std::memory_order_acq_rel)) {
        try {
            evrm::log_event(std::string("deferred-rendering.coverage-lost source=") + source +
                            " command=" + (name ? name : "unknown"));
        } catch (...) {}
    }
}
void unhooked_instance_command_resolved(const std::shared_ptr<InstanceState>& state, const char* name) noexcept {
    if (!state) return;
    state->unhooked_command_resolved.store(true, std::memory_order_release);
    std::vector<std::shared_ptr<DeviceState>> matching;
    try {
        std::lock_guard<std::mutex> guard(state_mutex);
        for (const auto& entry : devices)
            if (entry.second && entry.second->parent == state) matching.push_back(entry.second);
    } catch (...) {}
    if (!state->unhooked_command_logged.exchange(true, std::memory_order_acq_rel)) {
        try {
            evrm::log_event(std::string("deferred-rendering.coverage-lost source=instance command=") +
                            (name ? name : "unknown"));
        } catch (...) {}
    }
    for (const auto& device : matching) unhooked_device_command_resolved(device, name, "instance");
}
void native_begin_rendering(const std::shared_ptr<DeviceState>& state, VkCommandBuffer command,
                            const VkRenderingInfo* info, PFN_vkCmdBeginRendering exact_next) noexcept {
    native_before_command(state, command);
    if (state && state->native && info) state->native->incoming_rendering(command, *info);
    if (!state || !state->deferred || !info ||
        !state->deferred->begin_rendering(command, *info, exact_next, true, current_thread_id())) {
        if (state && state->native) state->native->rendering_unavailable(command);
        exact_next(command, info);
    }
}
std::shared_ptr<std::recursive_mutex> queue_mutex(const std::shared_ptr<DeviceState>& state, VkQueue queue) {
    std::lock_guard<std::mutex> guard(state->queue_table_mutex);
    auto& mutex = state->queue_mutexes[queue];
    if (!mutex) mutex = std::make_shared<std::recursive_mutex>();
    return mutex;
}
struct AllQueueLocks {
    std::unique_lock<std::mutex> table;
    std::vector<std::unique_lock<std::recursive_mutex>> locks;
    explicit AllQueueLocks(const std::shared_ptr<DeviceState>& state) : table(state->queue_table_mutex) {
        for (const auto& item : state->queue_mutexes) locks.emplace_back(*item.second);
    }
};
HWND surface_window(const std::shared_ptr<InstanceState>& state,VkSurfaceKHR surface)noexcept {
    try{if(!state)return nullptr;std::lock_guard<std::mutex> guard(state->surface_mutex);const auto found=state->surfaces.find(surface);return found==state->surfaces.end()?nullptr:found->second;}
    catch(...){return nullptr;}
}
std::uint32_t presentation_family(const std::shared_ptr<DeviceState>& state,VkQueue queue)noexcept {
    try{std::lock_guard<std::mutex> guard(state->queue_table_mutex);const auto found=state->queue_families.find(queue);return found==state->queue_families.end()?UINT32_MAX:found->second;}
    catch(...){return UINT32_MAX;}
}

void log_device_capabilities(const std::shared_ptr<InstanceState>& parent, VkPhysicalDevice physical,
                             const VkDeviceCreateInfo& info,
                             const evrm::DeviceFeaturesObservation& features) noexcept {
    try {
        std::string event = "device.features status=" + std::to_string(static_cast<unsigned>(features.status)) +
            " complete=" + std::to_string(features.complete);
        const auto append = [&](const char* name, const evrm::DeviceFeatureFlag& flag) {
            event += " " + std::string(name) + "=" + (flag.available ? (flag.enabled ? "1" : "0") : "unavailable") +
                     " source=" + std::to_string(static_cast<unsigned>(flag.source));
        };
        append("geometryShader", features.geometry_shader);
        append("fragmentStoresAndAtomics", features.fragment_stores_and_atomics);
        append("independentBlend", features.independent_blend);
        append("dynamicRendering", features.dynamic_rendering);
        append("meshShader", features.mesh_shader);
        append("descriptorBindingPartiallyBound", features.descriptor_binding_partially_bound);
        event += " base=" + std::to_string(features.p_enabled_features_present) +
                 " features2=" + std::to_string(features.features2_present) +
                 " vulkan12=" + std::to_string(features.vulkan12_present) +
                 " indexing=" + std::to_string(features.descriptor_indexing_present) + " chain=";
        for (const auto type : features.chain_s_types) event += std::to_string(static_cast<int>(type)) + ",";
        evrm::log_event(event);
        for (const auto& extension : features.enabled_extensions) evrm::log_event("device.extension name=" + extension);

        const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            parent->get_proc(parent->handle, "vkGetPhysicalDeviceProperties"));
        if (properties) {
            VkPhysicalDeviceProperties values{};
            properties(physical, &values);
            evrm::log_event("device.limits maxBoundDescriptorSets=" + std::to_string(values.limits.maxBoundDescriptorSets) +
                " maxPerStageStorageBuffers=" + std::to_string(values.limits.maxPerStageDescriptorStorageBuffers) +
                " maxDescriptorSetStorageBuffers=" + std::to_string(values.limits.maxDescriptorSetStorageBuffers) +
                " maxDescriptorSetUniformBuffers=" + std::to_string(values.limits.maxDescriptorSetUniformBuffers) +
                " maxPerStageUniformBuffers=" + std::to_string(values.limits.maxPerStageDescriptorUniformBuffers) +
                " maxUniformBufferRange=" + std::to_string(values.limits.maxUniformBufferRange) +
                " maxStorageBufferRange=" + std::to_string(values.limits.maxStorageBufferRange) +
                " minUniformBufferOffsetAlignment=" + std::to_string(values.limits.minUniformBufferOffsetAlignment) +
                " minStorageBufferOffsetAlignment=" + std::to_string(values.limits.minStorageBufferOffsetAlignment) +
                " apiVersion=" + std::to_string(values.apiVersion));
        }
        const auto queues = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            parent->get_proc(parent->handle, "vkGetPhysicalDeviceQueueFamilyProperties"));
        if (queues && info.queueCreateInfoCount <= 64 && (info.pQueueCreateInfos || !info.queueCreateInfoCount)) {
            uint32_t count = 0;
            queues(physical, &count, nullptr);
            if (count && count <= 256) {
                std::vector<VkQueueFamilyProperties> values(count);
                queues(physical, &count, values.data());
                if (count <= values.size()) for (uint32_t i = 0; i < info.queueCreateInfoCount; ++i) {
                    const auto& requested = info.pQueueCreateInfos[i];
                    if (requested.queueFamilyIndex < count)
                        evrm::log_event("device.queue family=" + std::to_string(requested.queueFamilyIndex) +
                            " flags=" + std::to_string(values[requested.queueFamilyIndex].queueFlags) +
                            " requested=" + std::to_string(requested.queueCount));
                }
            }
        }
    } catch (...) { evrm::log_event("device.capabilities.observation.failed"); }
}
}

EVRM_EXPORT VkResult VKAPI_CALL vkCreateInstance(
    const VkInstanceCreateInfo* info, const VkAllocationCallbacks* allocator, VkInstance* instance) {
    if (!info || !instance) return VK_ERROR_INITIALIZATION_FAILED;
    auto chain = find_link<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!chain || !chain->u.pLayerInfo || !chain->u.pLayerInfo->pfnNextGetInstanceProcAddr)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto link = chain->u.pLayerInfo;
    const auto next_get_proc = link->pfnNextGetInstanceProcAddr;
    const auto next_physical_proc = link->pfnNextGetPhysicalDeviceProcAddr;
    const auto next_create = reinterpret_cast<PFN_vkCreateInstance>(next_get_proc(nullptr, "vkCreateInstance"));
    if (!next_create) return VK_ERROR_INITIALIZATION_FAILED;
    chain->u.pLayerInfo = link->pNext;
    const VkResult result = next_create(info, allocator, instance);
    if (result != VK_SUCCESS) return result;
    const auto next_destroy = reinterpret_cast<PFN_vkDestroyInstance>(next_get_proc(*instance, "vkDestroyInstance"));
    evrm::initialize_runtime_startup_environment();
    try {
        auto state = std::make_shared<InstanceState>();
        state->handle = *instance;
        state->get_proc = next_get_proc;
        state->get_physical_proc = next_physical_proc;
        state->destroy = next_destroy;
        state->active=evrm::runtime_startup_context().ready();
        if (info->pApplicationInfo && info->pApplicationInfo->apiVersion)
            state->api_version = info->pApplicationInfo->apiVersion;
        {
            std::lock_guard<std::mutex> guard(state_mutex);
            instances.emplace(dispatch_key(*instance), std::move(state));
        }
        evrm::log_event("instance.created app=" + std::string(info->pApplicationInfo && info->pApplicationInfo->pApplicationName
                        ? info->pApplicationInfo->pApplicationName : "unknown"));
        return result;
    } catch (...) {
        if (next_destroy) next_destroy(*instance, allocator);
        *instance = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
}

EVRM_EXPORT void VKAPI_CALL vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks* allocator) {
    const auto state = instance_state(instance);
    if (!state) return;
    {
        std::lock_guard<std::mutex> guard(state_mutex);
        instances.erase(dispatch_key(instance));
    }
    state->destroy(instance, allocator);
    evrm::log_event("instance.destroyed");
}

EVRM_EXPORT VkResult VKAPI_CALL vkCreateWin32SurfaceKHR(VkInstance instance,const VkWin32SurfaceCreateInfoKHR* info,const VkAllocationCallbacks* allocator,VkSurfaceKHR* surface){
    const auto state=instance_state(instance);if(!state)return VK_ERROR_INITIALIZATION_FAILED;
    const auto next=reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(state->get_proc(instance,"vkCreateWin32SurfaceKHR"));if(!next)return VK_ERROR_INITIALIZATION_FAILED;
    const auto result=next(instance,info,allocator,surface);
    if(result==VK_SUCCESS&&info&&surface)try{std::lock_guard<std::mutex> guard(state->surface_mutex);state->surfaces[*surface]=info->hwnd;}catch(...){}
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkDestroySurfaceKHR(VkInstance instance,VkSurfaceKHR surface,const VkAllocationCallbacks* allocator){
    const auto state=instance_state(instance);if(!state)return;
    const auto next=reinterpret_cast<PFN_vkDestroySurfaceKHR>(state->get_proc(instance,"vkDestroySurfaceKHR"));if(!next)return;
    try{std::lock_guard<std::mutex> guard(state->surface_mutex);state->surfaces.erase(surface);}catch(...){}
    next(instance,surface,allocator);
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateDevice(
    VkPhysicalDevice physical, const VkDeviceCreateInfo* info, const VkAllocationCallbacks* allocator, VkDevice* device) {
    if (!info || !device) return VK_ERROR_INITIALIZATION_FAILED;
    if (evrm::vulkan_chain_has_cycle(info->pNext)) return VK_ERROR_INITIALIZATION_FAILED;
    auto chain = find_link<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    const auto parent = instance_state(physical);
    if (!chain || !chain->u.pLayerInfo || !parent) return VK_ERROR_INITIALIZATION_FAILED;
    const auto link = chain->u.pLayerInfo;
    const auto next_get_proc = link->pfnNextGetDeviceProcAddr;
    const auto set_loader_data = device_loader_callback(info->pNext);
    const auto next_create = reinterpret_cast<PFN_vkCreateDevice>(link->pfnNextGetInstanceProcAddr(parent->handle, "vkCreateDevice"));
    if (!next_get_proc || !next_create) return VK_ERROR_INITIALIZATION_FAILED;
    const auto features = evrm::inspect_device_features(*info);
    chain->u.pLayerInfo = link->pNext;
    const VkResult result = next_create(physical, info, allocator, device);
    if (result != VK_SUCCESS) return result;
    log_device_capabilities(parent, physical, *info, features);
    const auto next_destroy = reinterpret_cast<PFN_vkDestroyDevice>(next_get_proc(*device, "vkDestroyDevice"));
    const auto& startup=evrm::runtime_startup_context();
    try {
        auto state = std::make_shared<DeviceState>();
        state->handle = *device;
        state->parent=parent;
        state->remove_player_light=startup.ready();
        if(startup.ready())try{
            const auto properties=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(parent->get_proc(parent->handle,"vkGetPhysicalDeviceProperties"));
            const auto memory=reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(parent->get_proc(parent->handle,"vkGetPhysicalDeviceMemoryProperties"));
            if(properties){VkPhysicalDeviceProperties value{};properties(physical,&value);auto& gpu=state->report_gpu;gpu.available=true;gpu.model.assign(value.deviceName,std::find(value.deviceName,value.deviceName+VK_MAX_PHYSICAL_DEVICE_NAME_SIZE,'\0'));
                gpu.vendor=value.vendorID;gpu.device=value.deviceID;gpu.driver_version=value.driverVersion;gpu.api_version=value.apiVersion;gpu.shared_memory=value.deviceType==VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;}
            if(memory){VkPhysicalDeviceMemoryProperties value{};memory(physical,&value);for(unsigned i=0;i<value.memoryHeapCount&&i<VK_MAX_MEMORY_HEAPS;++i)if(value.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)state->report_gpu.local_bytes+=value.memoryHeaps[i].size;}
        }catch(...){}
        state->get_proc = next_get_proc;
        if(parent->active)initialize_device_dispatch(*state);
        state->destroy = next_destroy;
        state->present = reinterpret_cast<PFN_vkQueuePresentKHR>(next_get_proc(*device, "vkQueuePresentKHR"));
        if(startup.ready())state->graphics = std::make_shared<evrm::GraphicsState>(*device, next_get_proc);
        try{
            // Without present fences the menu still runs: it finishes each of its
            // frames before Present instead of asking Present to report completion.
            if(startup.ready()){const bool present_fences=evrm::mod_menu_device_supported(*info);
                state->overlay=std::make_shared<evrm::ModOverlay>(parent->handle,physical,*device,parent->get_proc,next_get_proc,set_loader_data,true,VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,present_fences);
                evrm::log_event(present_fences?"mod-menu.completion mode=present-fence":"mod-menu.completion mode=draw-fence");}
        }catch(...){evrm::log_event("mod-menu.initialization-unavailable");}
        try {
            if (startup.ready()) {
                if (!parent->unhooked_command_resolved.load(std::memory_order_acquire) &&
                    evrm::rendering_command_coverage_supported(parent->api_version, features)) {
                    const auto get_families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
                        parent->get_proc(parent->handle, "vkGetPhysicalDeviceQueueFamilyProperties"));
                    uint32_t count = 0;
                    if (get_families) get_families(physical, &count, nullptr);
                    if (count && count <= state->deferred_family_flags.size()) {
                        std::array<VkQueueFamilyProperties, 64> families{};
                        const auto capacity = count;
                        get_families(physical, &count, families.data());
                        if (count <= capacity) {
                            for (uint32_t i = 0; i < count; ++i) state->deferred_family_flags[i] = families[i].queueFlags;
                            state->deferred = std::make_shared<evrm::DeferredRenderingRuntime>();
                            evrm::log_event("deferred-rendering.enabled command-order-proof-only; no private preparation or suppression");
                        } else evrm::log_event_lazy([&] {
                            return "deferred-rendering.declined reason=queue-family-count-changed count="+
                                std::to_string(count)+" queried="+std::to_string(capacity);
                        });
                    } else if (get_families) {
                        evrm::log_event_lazy([&] {
                            return "deferred-rendering.declined reason=queue-family-count count="+
                                std::to_string(count)+" limit="+std::to_string(state->deferred_family_flags.size());
                        });
                    } else {
                        evrm::log_event("deferred-rendering.declined reason=queue-family-query-unavailable");
                    }
                } else evrm::log_event("deferred-rendering.declined command coverage unavailable");
            }
        } catch (...) { evrm::log_event("deferred-rendering.initialization.failed"); }
        try {
            if(startup.ready())state->probe = std::make_shared<evrm::GpuProbe>(parent->handle, physical, *device, parent->get_proc, next_get_proc, set_loader_data);
        } catch (...) { evrm::log_event("probe.initialization.failed; original rendering retained"); }
        try {
            if(startup.ready())state->avatar = std::make_shared<evrm::AvatarRenderer>(*device);
        } catch (const std::exception& error) { evrm::log_event("avatar.initialization.failed " + std::string(error.what())); }
        try {
            const bool replacement=startup.ready();
            if(replacement)
                evrm::log_event("native-additive.gate request-api="+std::to_string(parent->api_version)+" device-shape="+std::to_string(evrm::native_rendering_environment_supported(parent->api_version,features)));
            if (replacement && state->deferred && state->avatar && state->avatar->enabled() &&
                evrm::native_rendering_environment_supported(parent->api_version,features)) {
                state->native=std::make_shared<evrm::NativeBackend>(parent->handle,physical,*device,parent->get_proc,next_get_proc,set_loader_data,startup.shaders_directory,true,replacement,
                    evrm::native_mtoon_shade_features_supported(features),
                    features.complete&&features.mesh_shader.available&&features.mesh_shader.enabled&&std::find(features.enabled_extensions.begin(),features.enabled_extensions.end(),"VK_EXT_mesh_shader")!=features.enabled_extensions.end(),&features,parent->api_version);
                evrm::log_event("native-replacement.enabled development-only; shared-commit; opaque-mask-only");
            }
        } catch (const std::exception& error) {
            evrm::log_event_lazy([&] { return std::string("native-additive.initialization.failed original rendering retained reason=")+error.what(); });
        } catch (...) { evrm::log_event("native-additive.initialization.failed original rendering retained reason=unknown-exception"); }
        const auto inserted = state;
        {
            std::lock_guard<std::mutex> guard(state_mutex);
            devices.emplace(dispatch_key(*device), std::move(state));
        }
        if (parent->unhooked_command_resolved.load(std::memory_order_acquire))
            unhooked_device_command_resolved(inserted, "instance-pre-create", "instance");
        evrm::log_event("device.created");
        if(startup.ready()){
            evrm::initialize_voice_inputs(&evrm::remote_voice::request);
            evrm::initialize_mod_settings_service(startup.state_directory);
            evrm::initialize_native_preview_handoff();
        }
        return result;
    } catch (...) {
        if (next_destroy) next_destroy(*device, allocator);
        *device = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
}

EVRM_EXPORT void VKAPI_CALL vkDestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator) {
    const auto state = device_state(device);
    if (!state) return;
#ifdef EVRM_DEV_HELPER
    evrm::dev_helper_resources_retired_device(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)));
#endif
    AllQueueLocks queues(state);
    {
        std::lock_guard<std::mutex> guard(state_mutex);
        devices.erase(dispatch_key(device));
    }
    state->overlay.reset();
    if(state->native){
        state->native->state().log_table_peaks();
        if(auto* memory=state->native->buffer_memory())memory->log_table_peaks();
        if(auto* images=state->native->image_memory())images->log_table_peaks();
    }
    state->native.reset();
    if(state->avatar)if(auto* worker=evrm::remote_voice::frame())worker->clear_present();
    state->avatar.reset();
    state->probe.reset();
    state->deferred.reset();
    state->destroy(device, allocator);
    evrm::log_event("device.destroyed frames=" + std::to_string(state->frame_count.load()));
}

EVRM_EXPORT VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info) {
    const auto cpu_started=std::chrono::steady_clock::now();
    const auto state = device_state(queue);
    if (!state || !state->present) return VK_ERROR_INITIALIZATION_FAILED;
    evrm::RuntimeHookSample present_cpu(evrm::RuntimeHookKind::PresentCpu,&state->hook_timing,cpu_started);
    evrm::service_voice_inputs();
    evrm::QueueDispatch queue_guard([&]{return queue_mutex(state,queue);},[&]{return state->overlay?presentation_family(state,queue):UINT32_MAX;});
    const auto frame = state->frame_count.fetch_add(1) + 1;
    bool consumed = false;
    const bool retry=info&&state->overlay&&state->overlay->retries_present(*info);
    bool native_pose_complete = false;
    std::array<evrm::AvatarCandidatePtr,16> avatar_candidates{};
    std::size_t avatar_candidate_count=0;
    auto* avatar_service=evrm::avatar_runtime_service();
    const auto avatar_subjects=avatar_service?avatar_service->subjects():nullptr;
    const bool replacement_enabled=avatar_service&&avatar_service->any_replacement_enabled();
    if(!retry){
        if(state->native){state->native->set_replacement_enabled(replacement_enabled);if(avatar_subjects)state->native->retain_player_models(*avatar_subjects);}
        if(state->avatar&&avatar_subjects)state->avatar->retain_player_models(*avatar_subjects);
    }
    if(!retry&&avatar_subjects&&(!state->native||!state->avatar||!state->probe)){
        const char* missing=!state->native?"native-backend-unavailable":!state->avatar?"avatar-renderer-unavailable":"capture-probe-unavailable";
        for(const auto& subject:*avatar_subjects)if(subject.candidate)
            evrm::observe_avatar_loading(subject.candidate->generation,evrm::AvatarLoadStage::Prerequisite,"waiting",missing);
    }
    if(!retry&&state->native&&state->avatar&&state->probe&&avatar_service&&avatar_subjects){
        uint32_t family=UINT32_MAX;
        if(state->probe->queue_family(queue,family)){
            for(const auto& subject:*avatar_subjects){
                const auto candidate=evrm::avatar_device_request(*avatar_service,state->avatar->prepared_player_model(subject.subject),subject.subject,
                    subject.selection&&state->native->player_model_ready(*subject.selection));
                if(!candidate){if(subject.candidate)evrm::observe_avatar_loading(subject.candidate->generation,evrm::AvatarLoadStage::Service,"waiting","device-request-unavailable",avatar_service->ready());if(subject.subject.empty()){std::string unused;state->avatar->stage_candidate({},false,unused);}continue;}
                evrm::observe_avatar_loading(candidate->generation,evrm::AvatarLoadStage::Prerequisite,"ready");
                const auto upload=state->native->prepare_player_model(queue,family,candidate);
                const char* upload_status=upload==evrm::NativeAvatarUploadState::Ready?"ready":upload==evrm::NativeAvatarUploadState::Pending?"pending":upload==evrm::NativeAvatarUploadState::Failed?"failed":"idle";
                evrm::observe_avatar_loading(candidate->generation,evrm::AvatarLoadStage::Upload,upload_status);
                std::string error;
                if(!state->avatar->stage_player_candidate(candidate,upload==evrm::NativeAvatarUploadState::Ready,error))
                    avatar_service->fail_candidate(candidate->generation,error.empty()?"Could not prepare model motion":error,candidate->subject);
                else if(upload==evrm::NativeAvatarUploadState::Failed)
                    avatar_service->fail_candidate(candidate->generation,"Could not prepare model graphics; current avatar kept",candidate->subject);
                else if(avatar_candidate_count<avatar_candidates.size())avatar_candidates[avatar_candidate_count++]=candidate;
            }
        }else{
            for(const auto& subject:*avatar_subjects)if(subject.candidate)
                evrm::observe_avatar_loading(subject.candidate->generation,evrm::AvatarLoadStage::Prerequisite,"waiting","presentation-queue-family-unavailable");
        }
    }
    const auto native_buffer_epoch=state->native?state->native->state().buffer_epoch():0;
    // Backend ownership is sampled before taking the renderer resource mutex;
    // model activation acquires those locks in the opposite call direction.
    // Publish even when the last replacement disappears and pose work is skipped.
    const auto remote_mouths=!retry&&state->avatar?state->avatar->remote_mouths(avatar_subjects.get()):std::nullopt;
    const auto pose_owners=!retry&&replacement_enabled&&info&&info->swapchainCount==1&&state->native&&state->avatar&&
        state->avatar->enabled()&&state->probe&&state->graphics&&avatar_subjects?
        state->native->player_pose_owners(native_buffer_epoch,*avatar_subjects):std::vector<evrm::NativePlayerPoseOwner>{};
    if (!retry && replacement_enabled && info && state->avatar && state->probe && state->graphics)
        native_pose_complete=state->avatar->before_present_players(queue,*info,*state->probe,*state->graphics,consumed,native_buffer_epoch,pose_owners,remote_mouths?&*remote_mouths:nullptr);
    for(std::size_t candidate_index=0;!retry&&candidate_index<avatar_candidate_count&&avatar_service&&state->native&&state->avatar;++candidate_index){
        const auto& avatar_candidate=avatar_candidates[candidate_index];
        struct Activation {evrm::NativeBackend* backend;evrm::AvatarRenderer* renderer;const evrm::AvatarCandidate* candidate=nullptr;};
        Activation activation{state->native.get(),state->avatar.get()};
        const auto commit=[](void* raw,const evrm::AvatarCandidate& candidate)noexcept{
            auto& item=*static_cast<Activation*>(raw);item.candidate=&candidate;
            return item.backend->activate_player_model(candidate,[](void* value,std::uint64_t epoch)noexcept{
                auto& item=*static_cast<Activation*>(value);return item.renderer->commit_player_candidate(*item.candidate,epoch);
            },&item);
        };
        const auto activation_started=std::chrono::steady_clock::now();
        if(evrm::activate_avatar_device(*avatar_service,avatar_candidate,commit,&activation)){
            native_pose_complete=true;
            const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-activation_started).count();
            evrm::log_event_lazy([&]{return "avatar-switch.activation-ms generation="+std::to_string(avatar_candidate->generation)+" elapsed="+std::to_string(elapsed);});
        }
    }
    if (!retry && replacement_enabled && state->native && state->avatar && state->probe) {
        uint32_t family=UINT32_MAX;
        const auto publication=native_pose_complete?state->avatar->native_publication():nullptr;
        if(state->probe->queue_family(queue,family))state->native->publish(queue,family,publication,publication?publication->source_buffer_epoch:0);
    }
    if (!retry && info && (!state->avatar || !state->avatar->enabled()))
        observe(state, [&](evrm::GpuProbe& probe) { probe.capture(queue, frame, false,
            consumed ? 0 : info->waitSemaphoreCount, consumed ? nullptr : info->pWaitSemaphores, &consumed); });
    VkPresentInfoKHR actual{};
    if (consumed) { actual = *info; actual.waitSemaphoreCount = 0; actual.pWaitSemaphores = nullptr; }
    evrm::ModOverlayPresentation menu;
    const VkPresentInfoKHR* presenting=consumed?&actual:info;
    if(info&&state->overlay){
        const auto family=queue_guard.family;
        const bool accessible=state->graphics&&info->swapchainCount==1&&info->pSwapchains&&info->pImageIndices&&state->graphics->swapchain_accessible(info->pSwapchains[0],info->pImageIndices[0],family);
        const auto& startup=evrm::runtime_startup_context();
        evrm::ModMenuStatus status;status.remote_voice=evrm::remote_voice::status();status.voice=evrm::selected_voice_mouth_snapshot().activity;status.starting=evrm::selected_voice_starting();status.save_failed=!startup.state_writable||evrm::mod_settings_save_failed();
        status.startup_ready=startup.ready();status.startup_version=startup.version.c_str();
        status.avatar=evrm::avatar_menu_snapshot();
        if(state->native&&status.avatar)status.mtoon=state->native->mtoon_menu_status(status.avatar->appearance,status.avatar->subject);
        status.report=evrm::debug_report_status();
        status.microphone=evrm::local_microphone_state();status.microphones=evrm::local_microphone_devices();
        if(avatar_service&&avatar_service->replacement_enabled()&&state->avatar)status.mouth=state->avatar->mouth_support();
        if(state->native&&state->native->mouth_gpu_unavailable())status.mouth=evrm::ModMouthSupport::Unavailable;
        state->overlay->before_present(queue,family,*info,consumed,accessible,status,menu);presenting=menu.view();
        if(!retry&&evrm::debug_report_sources_pending())try{
            const auto local_avatar=evrm::avatar_runtime_snapshot();
            evrm::debug_report_observe_gpu(state->report_gpu);evrm::debug_report_observe_settings(evrm::mod_settings_snapshot(),local_avatar.get());
            if(state->avatar){const auto model=state->avatar->prepared_model();evrm::debug_report_observe_model(model.get());}
            if(state->graphics&&info->swapchainCount==1&&info->pSwapchains){const auto target=state->graphics->swapchain(info->pSwapchains[0]);
                const auto depth=state->graphics->scene_depth();evrm::debug_report_observe_view(target.extent.width,target.extent.height,depth?depth.format:0,depth?depth.samples:0);}
            evrm::debug_report_end_source_frame(GetTickCount64());
        }catch(...){} // Diagnostic-only data never controls rendering.
    }
    observe(state, [&](evrm::GpuProbe& probe) { probe.finish_frame(); });
    present_cpu.finish();
    const auto present_started=std::chrono::steady_clock::now();
#ifdef EVRM_DEV_HELPER
    HWND helper_present_window=nullptr;std::uint64_t helper_present_admission=0,helper_present_chain=0,helper_present_creation=0;
    const auto helper_present_device=std::uint64_t(reinterpret_cast<std::uintptr_t>(state->handle));
    if(state->graphics&&state->overlay&&info&&info->swapchainCount==1&&info->pSwapchains)try{
        const auto target=state->graphics->swapchain(info->pSwapchains[0]);helper_present_window=surface_window(state->parent,target.surface);
        helper_present_admission=state->overlay->input_admission(target.swapchain);helper_present_chain=std::uint64_t(reinterpret_cast<std::uintptr_t>(target.swapchain));helper_present_creation=target.generation;
        if(!evrm::dev_helper_bind_render_view(helper_present_window,helper_present_admission,helper_present_device,helper_present_chain,helper_present_creation))helper_present_admission=0;
    }catch(...){}
    // The helper's bookkeeping sits on both sides of the driver's call. Time the
    // call alone, so driver-present-ms means the same in helper and ordinary builds.
    evrm::dev_helper_presenting(frame,helper_present_device);
    const auto driver_started=std::chrono::steady_clock::now();
#else
    const auto driver_started=present_started;
#endif
    const auto result=menu.stop==VK_SUCCESS?state->present(queue,presenting):menu.stop;
#ifdef EVRM_DEV_HELPER
    const auto driver_ended=std::chrono::steady_clock::now();
    evrm::dev_helper_present(frame,GetTickCount64(),result,helper_present_window,helper_present_admission,helper_present_device,helper_present_chain,helper_present_creation,
        std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(driver_ended.time_since_epoch()).count()));
    const bool helper_due=state->graphics&&info&&info->swapchainCount==1&&info->pSwapchains&&evrm::dev_helper_renderer_due(GetTickCount64());
    if(helper_due)try{
        const auto target=state->graphics->swapchain(info->pSwapchains[0]);const auto depth=state->graphics->scene_depth();
        evrm::dev_helper_observe_renderer(state->report_gpu,target,depth,GetTickCount64());
        evrm::dev_helper_observe_timing(state->hook_timing,GetTickCount64());
    }catch(...){}
    // Read-only backend samples, each taken without waiting. One that comes
    // back incomplete because something was busy is tried again at the next present.
    if(state->native&&(helper_due||evrm::dev_helper_backend_due()))try{
        evrm::NativePrivateReuseSample reuse;const bool sampled=state->native->private_reuse_sample(reuse);
        const auto pool=[](const evrm::NativePrivateReusePool& p){return std::array<std::uint64_t,5>{p.available?1u:0u,p.created,p.reissued,p.idle,p.idle_bytes};};
        evrm::dev_helper_observe_reuse(sampled,reuse.enabled,{pool(reuse.volume),pool(reuse.probe),pool(reuse.buffer)},GetTickCount64());
        evrm::DevFallbackFact fallback;const bool judged=state->native->player_fallback_facts(fallback,GetTickCount64());
        if(judged)evrm::dev_helper_observe_fallback(fallback);
        evrm::dev_helper_backend_sampled(sampled&&judged&&reuse.volume.available&&reuse.probe.available&&reuse.buffer.available);
    }catch(...){}
    const auto present_elapsed=std::chrono::duration<double,std::milli>(driver_ended-driver_started).count();
#else
    const auto present_elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-driver_started).count();
#endif
    evrm::RuntimeHookSample post_present(evrm::RuntimeHookKind::PostPresent,&state->hook_timing);
    if(info&&state->overlay&&menu.stop==VK_SUCCESS)state->overlay->presented(menu,result);
    if(info&&state->overlay&&(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR)&&info->swapchainCount==1&&info->pSwapchains){
        const auto stamp=std::chrono::duration_cast<std::chrono::microseconds>(present_started.time_since_epoch()).count();
        const auto source=std::uint64_t(reinterpret_cast<std::uintptr_t>(info->pSwapchains[0]))^std::uint64_t(reinterpret_cast<std::uintptr_t>(state->handle));
        evrm::debug_report_presented(std::uint64_t(stamp),source,state->overlay->menu_open(),evrm::debug_report_busy());}
    evrm::poll_voice_inputs(GetTickCount64());
    try{if(state->native){
        double average=-1,maximum=0;
        {std::lock_guard<std::mutex> timing_guard(state->present_timing_mutex);
            state->driver_present_ms+=present_elapsed;state->driver_present_max_ms=std::max(state->driver_present_max_ms,present_elapsed);
            if(++state->driver_present_samples==300){average=state->driver_present_ms/300;maximum=state->driver_present_max_ms;
                state->driver_present_ms=0;state->driver_present_max_ms=0;state->driver_present_samples=0;}
        }
        if(average>=0)evrm::log_event("native-replacement.driver-present-ms average="+std::to_string(average)+" maximum="+std::to_string(maximum));
    }
    if(frame%300==0){
        const auto rows=state->hook_timing.take();
        std::string message="native-hook-timing unit=us scopes=inclusive hot-period=256 sampling=rotating-block replacement="+std::to_string(replacement_enabled);
        for(unsigned n=0;n<evrm::runtime_hook_count;++n){const auto kind=static_cast<evrm::RuntimeHookKind>(n);const auto& row=rows[n];
            message+=" "+std::string(evrm::runtime_hook_name(kind))+"={samples:"+std::to_string(row.samples)+
                ",period:"+std::to_string(evrm::runtime_hook_period(kind))+",mean:"+std::to_string(row.samples?double(row.total_ns)/row.samples/1000:0)+
                ",max:"+std::to_string(double(row.max_ns)/1000)+"}";
        }
        evrm::log_event(message);
    }
    if (frame == 1 || frame % 600 == 0)
        evrm::log_event("frame.presented count=" + std::to_string(frame) + " result=" + std::to_string(result));
    }catch(...){} // Diagnostics cannot alter the completed driver Present result.
    post_present.finish();
    return result;
}

#include "runtime_hooks.inl"
#include "graphics_hooks.inl"
#include "command_trace_hooks.inl"
#include "command_forwarders.generated.inl"

namespace {
void initialize_device_dispatch(DeviceState& state)noexcept {
    static const char* const names[]={
#define EVRM_DISPATCH_NAME(name_) #name_,
        EVRM_DEVICE_HOOK_NAMES(EVRM_DISPATCH_NAME)
        EVRM_GRAPHICS_HOOK_NAMES(EVRM_DISPATCH_NAME)
        EVRM_TRACE_HOOK_NAMES(EVRM_DISPATCH_NAME)
        EVRM_FORWARD_COMMAND_HOOK_NAMES(EVRM_DISPATCH_NAME)
#undef EVRM_DISPATCH_NAME
    };
    const bool ready=state.dispatch_cache.seed(state.handle,state.get_proc,names,sizeof(names)/sizeof(names[0]));
    try{evrm::log_event(std::string("device.dispatch-cache status=")+(ready?"ready":"direct-fallback")+
        " entries="+std::to_string(state.dispatch_cache.size()));}catch(...){}
}
}

// Kept by the exported entry point even with dead-stripping enabled. Release
// packaging reads these bytes without loading the DLL; helper and unknown
// flavors must never enter the normal distributable.
EVRM_EXPORT const char* VKAPI_CALL evrmRuntimeBuildFlavor() {
#ifdef EVRM_DEV_HELPER
    return "EnshroudedVRM.RuntimeFlavor.helper-v1";
#else
    return "EnshroudedVRM.RuntimeFlavor.normal-v1";
#endif
}

EVRM_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0) return as_proc(vkGetInstanceProcAddr);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return as_proc(vkGetDeviceProcAddr);
    if (std::strcmp(name, "vkCreateInstance") == 0) return as_proc(vkCreateInstance);
    if (std::strcmp(name, "vkDestroyInstance") == 0) return as_proc(vkDestroyInstance);
    if (std::strcmp(name, "vkCreateDevice") == 0) return as_proc(vkCreateDevice);
    if (std::strcmp(name, "vkDestroyDevice") == 0) return as_proc(vkDestroyDevice);
    const auto state = instance_state(instance);
    if (!state) return nullptr;
    if(!state->active)return state->get_proc(instance,name);
    if(!std::strcmp(name,"vkCreateWin32SurfaceKHR")&&state->get_proc(instance,name))return as_proc(vkCreateWin32SurfaceKHR);
    if(!std::strcmp(name,"vkDestroySurfaceKHR")&&state->get_proc(instance,name))return as_proc(vkDestroySurfaceKHR);
#define EVRM_INSTANCE_HOOK(name_) if (std::strcmp(name, #name_) == 0) return state->get_proc(instance, name) ? as_proc(name_) : nullptr;
    EVRM_DEVICE_HOOK_NAMES(EVRM_INSTANCE_HOOK)
    EVRM_GRAPHICS_HOOK_NAMES(EVRM_INSTANCE_HOOK)
    EVRM_TRACE_HOOK_NAMES(EVRM_INSTANCE_HOOK)
    EVRM_FORWARD_COMMAND_HOOK_NAMES(EVRM_INSTANCE_HOOK)
#undef EVRM_INSTANCE_HOOK
    if (std::strcmp(name, "vkQueuePresentKHR") == 0) return state->get_proc(instance, name) ? as_proc(vkQueuePresentKHR) : nullptr;
    const auto next = state->get_proc(instance, name);
    if (next && evrm::command_recording_symbol_name(name))
        unhooked_instance_command_resolved(state, name);
    return next;
}

EVRM_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return as_proc(vkGetDeviceProcAddr);
    const auto state = device_state(device);
    if (!state) return nullptr;
    if(!state->parent->active && std::strcmp(name,"vkDestroyDevice"))return state->get_proc(device,name);
#define EVRM_DEVICE_HOOK(name_) if (std::strcmp(name, #name_) == 0) return state->get_proc(device, name) ? as_proc(name_) : nullptr;
    EVRM_DEVICE_HOOK_NAMES(EVRM_DEVICE_HOOK)
    EVRM_GRAPHICS_HOOK_NAMES(EVRM_DEVICE_HOOK)
    EVRM_TRACE_HOOK_NAMES(EVRM_DEVICE_HOOK)
    EVRM_FORWARD_COMMAND_HOOK_NAMES(EVRM_DEVICE_HOOK)
#undef EVRM_DEVICE_HOOK
    if (std::strcmp(name, "vkCreateDescriptorUpdateTemplateKHR") == 0 && state->get_proc(device, "vkCreateDescriptorUpdateTemplate")) return as_proc(vkCreateDescriptorUpdateTemplate);
    if (std::strcmp(name, "vkDestroyDescriptorUpdateTemplateKHR") == 0 && state->get_proc(device, "vkDestroyDescriptorUpdateTemplate")) return as_proc(vkDestroyDescriptorUpdateTemplate);
    if (std::strcmp(name, "vkUpdateDescriptorSetWithTemplateKHR") == 0 && state->get_proc(device, "vkUpdateDescriptorSetWithTemplate")) return as_proc(vkUpdateDescriptorSetWithTemplate);
    if (std::strcmp(name, "vkDestroyDevice") == 0) return as_proc(vkDestroyDevice);
    if (std::strcmp(name, "vkQueuePresentKHR") == 0 && state->present) return as_proc(vkQueuePresentKHR);
    const auto next = state->get_proc(device, name);
    if (next && evrm::command_recording_symbol_name(name))
        unhooked_device_command_resolved(state, name, "device");
    return next;
}

EVRM_EXPORT PFN_vkVoidFunction VKAPI_CALL evrmGetPhysicalDeviceProcAddr(VkInstance instance, const char* name) {
    const auto state = instance_state(instance);
    if (!state || !name) return nullptr;
    return state->get_physical_proc ? state->get_physical_proc(instance, name) : state->get_proc(instance, name);
}

EVRM_EXPORT VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* info) {
    if (!info || info->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT || info->loaderLayerInterfaceVersion < 1)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (info->loaderLayerInterfaceVersion > 2) info->loaderLayerInterfaceVersion = 2;
    info->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    info->pfnGetDeviceProcAddr = vkGetDeviceProcAddr;
    info->pfnGetPhysicalDeviceProcAddr = evrmGetPhysicalDeviceProcAddr;
    return VK_SUCCESS;
}
