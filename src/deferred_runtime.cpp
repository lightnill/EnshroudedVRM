#include "deferred_runtime.hpp"
#include "runtime_log.hpp"
#include <algorithm>
#include <cstring>
#include <string_view>
#include <utility>

namespace evrm {
bool rendering_independent_state(const char* name) noexcept {
    if(!name)return false;
    // Khronos command properties mark these exact commands as State with
    // Render Pass Scope Both. Do not infer safety from a vkCmdSet prefix:
    // events and dynamic-rendering attachment mappings must still flush.
    static constexpr std::array<std::string_view,10> independent{{
        "vkCmdBindPipeline","vkCmdBindDescriptorSets","vkCmdBindVertexBuffers","vkCmdBindIndexBuffer",
        "vkCmdPushConstants","vkCmdSetViewport","vkCmdSetScissor","vkCmdSetStencilReference",
        "vkCmdSetStencilCompareMask","vkCmdSetStencilWriteMask"
    }};
    for(const auto command:independent)if(std::strcmp(name,command.data())==0)return true;
    return false;
}
bool rendering_command_coverage_supported(std::uint32_t version,const DeviceFeaturesObservation& observation) noexcept {
    if(!observation.complete||observation.status!=DeviceFeatureStatus::ok||
       observation.declared_extension_count!=observation.enabled_extensions.size())return false;
    if(!version)version=VK_API_VERSION_1_0;
    // Unhooked vkCmd* entries, including newer core commands, dynamically
    // disable deferral at vkGetDeviceProcAddr / vkGetInstanceProcAddr.
    return VK_API_VERSION_VARIANT(version)==0&&VK_API_VERSION_MAJOR(version)==1;
}
bool command_recording_symbol_name(const char* name) noexcept {
    return name&&std::strncmp(name,"vkCmd",5)==0&&name[5]!='\0';
}
bool rendering_scope_sensitive(const char* name) noexcept {
    if(!name)return true;
    static constexpr std::array<std::string_view,18> scopes{{
        "vkCmdBeginQuery","vkCmdEndQuery","vkCmdBeginQueryIndexedEXT","vkCmdEndQueryIndexedEXT",
        "vkCmdBeginConditionalRenderingEXT","vkCmdEndConditionalRenderingEXT",
        "vkCmdBeginTransformFeedbackEXT","vkCmdEndTransformFeedbackEXT","vkCmdExecuteCommands",
        "vkCmdBeginRenderPass","vkCmdEndRenderPass","vkCmdNextSubpass",
        "vkCmdBeginRenderPass2","vkCmdBeginRenderPass2KHR","vkCmdEndRenderPass2","vkCmdEndRenderPass2KHR",
        "vkCmdNextSubpass2","vkCmdNextSubpass2KHR"
    }};
    for(const auto scope:scopes)if(std::strncmp(name,scope.data(),scope.size()+1)==0)return true;
    return false;
}

DeferredRenderingRuntime::Pool* DeferredRenderingRuntime::find_pool(VkCommandPool handle) noexcept {
    if(handle)for(auto& pool:pools_)if(pool.handle==handle)return &pool;
    return nullptr;
}
DeferredRenderingRuntime::Command* DeferredRenderingRuntime::find_command(VkCommandBuffer handle) noexcept {
    if(handle)for(auto& command:commands_)if(command.handle==handle)return &command;
    return nullptr;
}
void DeferredRenderingRuntime::reset_recording(Command& command) noexcept {
    command.pending.discard();command.begin=nullptr;command.owner_thread=0;
    command.recording=false;command.rendering_active=false;command.tainted=false;command.one_time=false;
}
void DeferredRenderingRuntime::retire(Command& command) noexcept {
    reset_recording(command);command.handle=VK_NULL_HANDLE;command.pool=VK_NULL_HANDLE;
    command.primary=false;command.pool_eligible=false;command.family=UINT32_MAX;
}
void DeferredRenderingRuntime::retire_pool_commands(VkCommandPool pool) noexcept {
    for(auto& command:commands_)if(command.handle&&command.pool==pool)retire(command);
}
void DeferredRenderingRuntime::pool_created(VkCommandPool handle,const VkCommandPoolCreateInfo& info,VkQueueFlags family) noexcept {
    try {
        std::lock_guard<std::mutex> lock(mutex_);if(!handle)return;
        retire_pool_commands(handle);auto* found=find_pool(handle);
        if(!found)for(auto& pool:pools_)if(!pool.handle){found=&pool;break;}
        if(!found){
            if(!std::exchange(pool_limit_logged_,true))log_event_lazy([&]{
                return "deferred-rendering.table-full table=command-pools capacity="+std::to_string(pools_.size());
            });
            return;
        }
        constexpr auto supported=VK_COMMAND_POOL_CREATE_TRANSIENT_BIT|VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        constexpr auto required=VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT;
        found->handle=handle;found->family=info.queueFamilyIndex;found->eligible=info.sType==VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO&&!info.pNext&&
            !(info.flags&~supported)&&(family&required)==required;
    }catch(...){}
}
void DeferredRenderingRuntime::pool_destroyed(VkCommandPool handle) noexcept {
    try {
        std::lock_guard<std::mutex> lock(mutex_);if(!handle)return;
        retire_pool_commands(handle);if(auto* pool=find_pool(handle))*pool={};
    }catch(...){}
}
void DeferredRenderingRuntime::pool_reset(VkCommandPool handle,VkResult result) noexcept {
    if(result!=VK_SUCCESS||!handle)return;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        for(auto& command:commands_)if(command.handle&&command.pool==handle)reset_recording(command);
    }catch(...){}
}
void DeferredRenderingRuntime::allocated(const VkCommandBufferAllocateInfo& info,const VkCommandBuffer* handles) noexcept {
    if(!handles)return;
    try {
        std::lock_guard<std::mutex> lock(mutex_);const auto* pool=find_pool(info.commandPool);
        const bool supported=info.sType==VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO&&!info.pNext&&
            info.commandBufferCount<=max_commands&&
            (info.level==VK_COMMAND_BUFFER_LEVEL_PRIMARY||info.level==VK_COMMAND_BUFFER_LEVEL_SECONDARY)&&pool;
        // Metadata stays bounded even when a legal native array is larger.
        // Matching old identities must still retire anywhere in that array.
        if(info.commandBufferCount>max_commands&&!std::exchange(allocation_limit_logged_,true))log_event_lazy([&]{
            return "deferred-rendering.allocation-declined count="+std::to_string(info.commandBufferCount)+
                " limit="+std::to_string(max_commands);
        });
        for(std::uint32_t i=0;i<info.commandBufferCount;++i) {
            const auto handle=handles[i];if(!handle)continue;
            if(auto* old=find_command(handle))retire(*old);
            if(!supported)continue;
            auto slot=std::find_if(commands_.begin(),commands_.end(),[](const Command& command){return !command.handle;});
            if(slot==commands_.end()){
                if(!std::exchange(command_limit_logged_,true))log_event_lazy([&]{
                    return "deferred-rendering.table-full table=command-buffers capacity="+std::to_string(commands_.size());
                });
                continue;
            }
            slot->handle=handle;slot->pool=info.commandPool;
            slot->primary=info.level==VK_COMMAND_BUFFER_LEVEL_PRIMARY;slot->pool_eligible=pool->eligible;slot->family=pool->family;
        }
    }catch(...){}
}
void DeferredRenderingRuntime::command_begin(VkCommandBuffer handle,const VkCommandBufferBeginInfo& info,VkResult result) noexcept {
    if(result!=VK_SUCCESS)return;
    try {
        std::lock_guard<std::mutex> lock(mutex_);auto* command=find_command(handle);if(!command)return;
        reset_recording(*command);command->recording=true;
        constexpr VkCommandBufferUsageFlags supported=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        command->tainted=info.sType!=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO||info.pNext||(info.flags&~supported);
        command->one_time=info.flags==VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        // pInheritanceInfo is ignored for primaries; secondaries never defer.
    }catch(...){}
}
void DeferredRenderingRuntime::command_reset(VkCommandBuffer handle,VkResult result) noexcept {
    if(result!=VK_SUCCESS)return;
    try {std::lock_guard<std::mutex> lock(mutex_);if(auto* command=find_command(handle))reset_recording(*command);}catch(...){}
}
void DeferredRenderingRuntime::command_freed(std::uint32_t count,const VkCommandBuffer* handles) noexcept {
    if(!handles)return;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        for(std::uint32_t i=0;i<count;++i)if(auto* command=find_command(handles[i]))retire(*command);
    }catch(...){}
}
void DeferredRenderingRuntime::command_end(VkCommandBuffer handle,VkResult) noexcept {
    try {
        std::lock_guard<std::mutex> lock(mutex_);if(auto* command=find_command(handle)) {
            command->recording=false;command->rendering_active=false;command->tainted=true;
            // Pending may only be discarded by a reset or retirement. If the
            // caller failed to flush before End, still return its exact begin.
        }
    }catch(...){}
}
bool DeferredRenderingRuntime::begin_rendering(VkCommandBuffer handle,const VkRenderingInfo& info,
                                               PFN_vkCmdBeginRendering entry,bool external_eligible,
                                               std::uint64_t caller_thread) noexcept {
    try {
        std::lock_guard<std::mutex> lock(mutex_);auto* command=find_command(handle);
        if(!command||!command->recording)return false;
        const bool nested=command->rendering_active;command->rendering_active=true;
        if(nested){command->tainted=true;return false;}
        if(deferral_disabled_.load(std::memory_order_acquire)||!external_eligible||!entry||!command->primary||!command->pool_eligible||command->tainted)return false;
        if(!command->pending.try_defer(info,true))return false;
        command->begin=entry;command->owner_thread=caller_thread;return true;
    }catch(...){return false;}
}
std::optional<NativeRenderingRelease> DeferredRenderingRuntime::before(VkCommandBuffer handle,DeferredRenderingCommand kind,bool taint) noexcept {
    try {
        std::lock_guard<std::mutex> lock(mutex_);auto* command=find_command(handle);if(!command)return {};
        if(taint)command->tainted=true;
        if(command->tainted||!command->recording||!command->rendering_active)kind=DeferredRenderingCommand::other;
        auto release=command->pending.before(kind);if(!release)return {};
        const auto entry=command->begin;command->begin=nullptr;command->owner_thread=0;
        return NativeRenderingRelease{handle,entry,std::move(*release)};
    }catch(...){return {};}
}
std::vector<NativeRenderingRelease> DeferredRenderingRuntime::disable_deferral(std::uint64_t caller_thread) noexcept {
    std::vector<NativeRenderingRelease> releases;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        deferral_disabled_.store(true,std::memory_order_release);
        std::size_t flush_count=0;
        for(auto& command:commands_)if(command.handle){
            command.tainted=true;
            if(caller_thread&&command.owner_thread==caller_thread&&command.pending.pending())++flush_count;
        }
        releases.reserve(flush_count);
        for(auto& command:commands_)if(command.handle&&caller_thread&&command.owner_thread==caller_thread&&command.pending.pending()){
            if(auto release=command.pending.before(DeferredRenderingCommand::other)){
                const auto entry=command.begin;command.begin=nullptr;command.owner_thread=0;
                releases.push_back(NativeRenderingRelease{command.handle,entry,std::move(*release)});
            }
        }
    }catch(...){deferral_disabled_.store(true,std::memory_order_release);}
    return releases;
}
bool DeferredRenderingRuntime::deferral_disabled() const noexcept {
    return deferral_disabled_.load(std::memory_order_acquire);
}
void DeferredRenderingRuntime::rendering_ended(VkCommandBuffer handle) noexcept {
    try {
        std::lock_guard<std::mutex> lock(mutex_);if(auto* command=find_command(handle)) {
            command->rendering_active=false;if(command->pending.pending())command->tainted=true;
        }
    }catch(...){}
}
std::optional<std::uint32_t> DeferredRenderingRuntime::pose_copy_family(VkCommandBuffer handle)noexcept {
    try{std::lock_guard<std::mutex> lock(mutex_);const auto* command=find_command(handle);
        if(command&&command->primary&&command->pool_eligible&&command->recording&&command->one_time&&
           !command->rendering_active&&!command->tainted&&command->family!=UINT32_MAX)return command->family;
    }catch(...){}return {};
}
} // namespace evrm
