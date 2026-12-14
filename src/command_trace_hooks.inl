// Command-pool lifecycle and recording boundaries used by the dispatch table.
#define EVRM_TRACE_HOOK_NAMES(X) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkResetCommandPool) \
    X(vkAllocateCommandBuffers) X(vkEndCommandBuffer) \
    X(vkCmdNextSubpass) X(vkCmdNextSubpass2) X(vkCmdNextSubpass2KHR) \
    X(vkCmdCopyBuffer) X(vkCmdCopyBuffer2) X(vkCmdCopyBuffer2KHR) \
    X(vkCmdFillBuffer) X(vkCmdUpdateBuffer) \
    X(vkCmdBeginQuery) X(vkCmdEndQuery) \
    X(vkCmdBeginConditionalRenderingEXT) X(vkCmdEndConditionalRenderingEXT)

EVRM_EXPORT void VKAPI_CALL vkCmdBeginQuery(VkCommandBuffer command, VkQueryPool pool, uint32_t query, VkQueryControlFlags flags) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdBeginQuery>(state, "vkCmdBeginQuery");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, pool, query, flags);
}
EVRM_EXPORT void VKAPI_CALL vkCmdEndQuery(VkCommandBuffer command, VkQueryPool pool, uint32_t query) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdEndQuery>(state, "vkCmdEndQuery");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, pool, query);
}
EVRM_EXPORT void VKAPI_CALL vkCmdBeginConditionalRenderingEXT(VkCommandBuffer command, const VkConditionalRenderingBeginInfoEXT* info) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdBeginConditionalRenderingEXT>(state, "vkCmdBeginConditionalRenderingEXT");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, info);
}
EVRM_EXPORT void VKAPI_CALL vkCmdEndConditionalRenderingEXT(VkCommandBuffer command) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdEndConditionalRenderingEXT>(state, "vkCmdEndConditionalRenderingEXT");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command);
}

EVRM_EXPORT VkResult VKAPI_CALL vkCreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkCommandPool* pool) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateCommandPool>(state, "vkCreateCommandPool");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, info, allocator, pool);
    if (result == VK_SUCCESS && info && pool && state->deferred) {
        const auto flags = info->queueFamilyIndex < state->deferred_family_flags.size()
            ? state->deferred_family_flags[info->queueFamilyIndex] : VkQueueFlags{0};
        state->deferred->pool_created(*pool, *info, flags);
    }
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkDestroyCommandPool(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks* allocator) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkDestroyCommandPool>(state, "vkDestroyCommandPool");
    if (!next) return;
#ifdef EVRM_DEV_HELPER
    evrm::dev_helper_command_pool_retired(device,pool,true);
#endif
    next(device, pool, allocator);
    if (state->deferred) state->deferred->pool_destroyed(pool);
    if (state->native) state->native->pool_destroyed(pool);
    observe_native(state,[&](evrm::NativeState& native){native.cube_pool_reset(pool,true);});
    observe(state,[&](evrm::GpuProbe& probe){probe.command_pool_reset(pool,true);});
}
EVRM_EXPORT VkResult VKAPI_CALL vkResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkResetCommandPool>(state, "vkResetCommandPool");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, pool, flags);
#ifdef EVRM_DEV_HELPER
    if(result==VK_SUCCESS)evrm::dev_helper_command_pool_retired(device,pool,false);
#endif
    if (state->deferred) state->deferred->pool_reset(pool, result);
    if (result == VK_SUCCESS && state->native) state->native->pool_reset(pool);
    if (result == VK_SUCCESS) observe_native(state,[&](evrm::NativeState& native){native.cube_pool_reset(pool,false);});
    if(result==VK_SUCCESS)observe(state,[&](evrm::GpuProbe& probe){probe.command_pool_reset(pool);});
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* commands) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkAllocateCommandBuffers>(state, "vkAllocateCommandBuffers");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, info, commands);
#ifdef EVRM_DEV_HELPER
    if(result==VK_SUCCESS&&info&&commands)evrm::dev_helper_command_allocated(device,*info,commands);
#endif
    if (result == VK_SUCCESS && info && state->deferred) state->deferred->allocated(*info, commands);
    if (result == VK_SUCCESS && info && state->native) state->native->allocated(*info,commands);
    if (result == VK_SUCCESS && info && commands) observe_native(state,[&](evrm::NativeState& native){native.cube_allocated(*info,commands);});
    if(result==VK_SUCCESS&&info)observe(state,[&](evrm::GpuProbe& probe){probe.commands_allocated(*info,commands);});
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer command) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkEndCommandBuffer>(state, "vkEndCommandBuffer");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    native_before_command(state, command);
    const auto result = next(command);
    if (state->deferred) state->deferred->command_end(command, result);
    if (state->native) state->native->command_end(command,result);
    observe_native(state,[&](evrm::NativeState& native){native.cube_command_end(command,result);});
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkCmdNextSubpass(VkCommandBuffer command, VkSubpassContents contents) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdNextSubpass>(state, "vkCmdNextSubpass");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, contents);
}
#define EVRM_TRACE_NEXT_SUBPASS(name) \
EVRM_EXPORT void VKAPI_CALL name(VkCommandBuffer command, const VkSubpassBeginInfo* begin, const VkSubpassEndInfo* end) { \
    const auto state = device_state(command); const auto next = device_proc<PFN_##name>(state, #name); if (!next) return; \
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true); \
    next(command, begin, end); \
}
EVRM_TRACE_NEXT_SUBPASS(vkCmdNextSubpass2)
EVRM_TRACE_NEXT_SUBPASS(vkCmdNextSubpass2KHR)
#undef EVRM_TRACE_NEXT_SUBPASS

EVRM_EXPORT void VKAPI_CALL vkCmdCopyBuffer(VkCommandBuffer command, VkBuffer source, VkBuffer destination,
    uint32_t count, const VkBufferCopy* regions) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdCopyBuffer>(state, "vkCmdCopyBuffer");
    if (!next) return;
    native_before_command(state, command);
    next(command, source, destination, count, regions);
}
#define EVRM_TRACE_COPY_BUFFER2(name) \
EVRM_EXPORT void VKAPI_CALL name(VkCommandBuffer command, const VkCopyBufferInfo2* info) { \
    const auto state = device_state(command); const auto next = device_proc<PFN_##name>(state, #name); if (!next) return; \
    native_before_command(state, command); \
    next(command, info); \
}
EVRM_TRACE_COPY_BUFFER2(vkCmdCopyBuffer2)
EVRM_TRACE_COPY_BUFFER2(vkCmdCopyBuffer2KHR)
#undef EVRM_TRACE_COPY_BUFFER2

EVRM_EXPORT void VKAPI_CALL vkCmdFillBuffer(VkCommandBuffer command, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size, uint32_t data) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdFillBuffer>(state, "vkCmdFillBuffer");
    if (!next) return;
    native_before_command(state, command);
    next(command, buffer, offset, size, data);
}
EVRM_EXPORT void VKAPI_CALL vkCmdUpdateBuffer(VkCommandBuffer command, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size, const void* data) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdUpdateBuffer>(state, "vkCmdUpdateBuffer");
    if (!next) return;
    native_before_command(state, command);
    next(command, buffer, offset, size, data);
}
