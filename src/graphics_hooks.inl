// Forward every native call unchanged; observe only successful creation/submission.
#ifdef EVRM_DEV_HELPER
#define EVRM_DEV_RECORD(command,dispatch) evrm::dev_helper_record_command(command,dispatch)
#define EVRM_DEV_CAPTURE_SUBMIT(count,submits) const auto dev_helper_work=evrm::dev_helper_capture_submits(count,submits)
#define EVRM_DEV_SUBMIT_RESULT(result) evrm::dev_helper_submission_result(dev_helper_work,result)
#else
#define EVRM_DEV_RECORD(command,dispatch) ((void)0)
#define EVRM_DEV_CAPTURE_SUBMIT(count,submits) ((void)0)
#define EVRM_DEV_SUBMIT_RESULT(result) ((void)0)
#endif
#define EVRM_GRAPHICS_HOOK_NAMES(X) \
    X(vkCreateImage) \
    X(vkDestroyImage) \
    X(vkCreateImageView) \
    X(vkDestroyImageView) \
    X(vkCreateSwapchainKHR) \
    X(vkDestroySwapchainKHR) \
    X(vkAcquireNextImageKHR) X(vkAcquireNextImage2KHR) \
    X(vkCreateRenderPass) \
    X(vkCreateRenderPass2) \
    X(vkCreateRenderPass2KHR) \
    X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) \
    X(vkDestroyFramebuffer) \
    X(vkCreateShaderModule) \
    X(vkDestroyShaderModule) \
    X(vkCreateGraphicsPipelines) \
    X(vkCreateComputePipelines) \
    X(vkDestroyPipeline) \
    X(vkBeginCommandBuffer) \
    X(vkResetCommandBuffer) \
    X(vkFreeCommandBuffers) \
    X(vkCmdBeginRenderPass) \
    X(vkCmdBeginRenderPass2) \
    X(vkCmdBeginRenderPass2KHR) \
    X(vkCmdEndRenderPass) \
    X(vkCmdEndRenderPass2) \
    X(vkCmdEndRenderPass2KHR) \
    X(vkCmdBeginRendering) \
    X(vkCmdBeginRenderingKHR) \
    X(vkCmdEndRendering) \
    X(vkCmdEndRenderingKHR) \
    X(vkCmdBindPipeline) \
    X(vkCmdSetViewport) \
    X(vkCmdSetScissor) \
    X(vkCmdPushConstants) \
    X(vkCmdDispatch) \
    X(vkCmdDispatchIndirect) \
    X(vkCmdDispatchBase) \
    X(vkCmdDispatchBaseKHR) \
    X(vkCmdDrawIndexedIndirect) \
    X(vkCmdDrawIndexedIndirectCount) \
    X(vkCmdDrawIndexedIndirectCountKHR) \
    X(vkCmdDrawIndexedIndirectCountAMD) \
    X(vkCmdPipelineBarrier) \
    X(vkCmdPipelineBarrier2) \
    X(vkCmdPipelineBarrier2KHR) \
    X(vkCmdExecuteCommands) \
    X(vkQueueSubmit) \
    X(vkQueueSubmit2) \
    X(vkQueueSubmit2KHR) \
    X(vkQueueBindSparse) X(vkDeviceWaitIdle)

EVRM_EXPORT VkResult VKAPI_CALL vkCreateImage(VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks* allocator, VkImage* image) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateImage>(state, "vkCreateImage");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, info, allocator, image);
#ifdef EVRM_DEV_HELPER
    if(result==VK_SUCCESS&&info&&image){evrm::DevResourceFact fact;fact.kind=evrm::DevResourceKind::Image;fact.format=info->format;fact.usage=info->usage;
        fact.width=info->extent.width;fact.height=info->extent.height;fact.depth=info->extent.depth;fact.samples=info->samples;
        evrm::dev_helper_resource_created(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)),std::uint64_t(reinterpret_cast<std::uintptr_t>(*image)),fact);}
#endif
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.image_created(*image, *info); });
    if(result==VK_SUCCESS&&info&&image&&state->native){
        auto source_guard=state->native->native_source_guard();
        observe_native(state,[&](evrm::NativeState& native){native.image_created(*image,*info);});
        if(auto* memory=state->native->image_memory())memory->image_created(*image,*info);
    }
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* allocator) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkDestroyImage>(state, "vkDestroyImage");
    if (!next) return;
#ifdef EVRM_DEV_HELPER
    evrm::dev_helper_resource_retired(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)),std::uint64_t(reinterpret_cast<std::uintptr_t>(image)),evrm::DevResourceKind::Image);
#endif
    // Retire metadata first so a new presentation cannot pick this resource.
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.image_destroyed(image); });
    {
        std::unique_lock<std::mutex> source_guard;if(state->native)source_guard=state->native->native_source_guard();
        observe_native(state,[&](evrm::NativeState& native){native.image_destroyed(image);});
        if(state->native)if(auto* memory=state->native->image_memory())memory->image_destroyed(image);
        next(device,image,allocator);
    }
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateImageView(VkDevice device, const VkImageViewCreateInfo* info, const VkAllocationCallbacks* allocator, VkImageView* view) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateImageView>(state, "vkCreateImageView");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, info, allocator, view);
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.view_created(*view, *info); });
    if(result==VK_SUCCESS&&info&&view&&state->native){
        auto source_guard=state->native->native_source_guard();
        observe_native(state,[&](evrm::NativeState& native){native.view_created(*view,*info);});
    }
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkDestroyImageView(VkDevice device, VkImageView view, const VkAllocationCallbacks* allocator) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkDestroyImageView>(state, "vkDestroyImageView");
    if (!next) return;
    {
        std::unique_lock<std::mutex> source_guard;if(state->native)source_guard=state->native->native_source_guard();
        observe_native(state,[&](evrm::NativeState& native){native.view_destroyed(view);});
        next(device,view,allocator);
    }
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.view_destroyed(view); });
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateSwapchainKHR>(state, "vkCreateSwapchainKHR");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, info, allocator, swapchain);
#ifdef EVRM_DEV_HELPER
    if(result==VK_SUCCESS&&info&&swapchain){evrm::DevResourceFact fact;fact.kind=evrm::DevResourceKind::Swapchain;fact.format=info->imageFormat;fact.usage=info->imageUsage;
        fact.width=info->imageExtent.width;fact.height=info->imageExtent.height;fact.depth=1;
        evrm::dev_helper_resource_created(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)),std::uint64_t(reinterpret_cast<std::uintptr_t>(*swapchain)),fact);}
#endif
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.swapchain_created(*swapchain, *info); });
    if(result==VK_SUCCESS&&info&&swapchain&&state->overlay&&state->graphics){
        state->overlay->swapchain_created(state->graphics->swapchain(*swapchain),surface_window(state->parent,info->surface),evrm::mod_overlay_shape(*info));
    }
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks* allocator) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkDestroySwapchainKHR>(state, "vkDestroySwapchainKHR");
    if (!next) return;
#ifdef EVRM_DEV_HELPER
    evrm::dev_helper_resource_retired(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)),std::uint64_t(reinterpret_cast<std::uintptr_t>(swapchain)),evrm::DevResourceKind::Swapchain);
#endif
    AllQueueLocks queues(state);
    if(state->overlay)state->overlay->swapchain_destroyed(swapchain);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.swapchain_destroyed(swapchain); });
    next(device, swapchain, allocator);
}
EVRM_EXPORT VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice device,VkSwapchainKHR swapchain,uint64_t timeout,VkSemaphore semaphore,VkFence fence,uint32_t* index){
    const auto state=device_state(device);const auto next=device_proc<PFN_vkAcquireNextImageKHR>(state,"vkAcquireNextImageKHR");if(!next)return VK_ERROR_INITIALIZATION_FAILED;
    const auto result=next(device,swapchain,timeout,semaphore,fence,index);
    if(state->overlay&&index&&(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR))state->overlay->acquired(swapchain,*index,result);
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkAcquireNextImage2KHR(VkDevice device,const VkAcquireNextImageInfoKHR* info,uint32_t* index){
    const auto state=device_state(device);const auto next=device_proc<PFN_vkAcquireNextImage2KHR>(state,"vkAcquireNextImage2KHR");if(!next)return VK_ERROR_INITIALIZATION_FAILED;
    const auto result=next(device,info,index);
    if(state->overlay&&info&&info->deviceMask==1&&index&&(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR))state->overlay->acquired(info->swapchain,*index,result);
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateRenderPass(VkDevice device, const VkRenderPassCreateInfo* info, const VkAllocationCallbacks* allocator, VkRenderPass* pass) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateRenderPass>(state, "vkCreateRenderPass");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, info, allocator, pass);
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.renderpass_created(*pass, *info); });
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateRenderPass2(VkDevice device, const VkRenderPassCreateInfo2* info, const VkAllocationCallbacks* allocator, VkRenderPass* pass) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateRenderPass2>(state, "vkCreateRenderPass2");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, info, allocator, pass);
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.renderpass2_created(*pass, *info); });
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateRenderPass2KHR(VkDevice device, const VkRenderPassCreateInfo2* info, const VkAllocationCallbacks* allocator, VkRenderPass* pass) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateRenderPass2KHR>(state, "vkCreateRenderPass2KHR");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, info, allocator, pass);
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.renderpass2_created(*pass, *info); });
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkDestroyRenderPass(VkDevice device, VkRenderPass pass, const VkAllocationCallbacks* allocator) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkDestroyRenderPass>(state, "vkDestroyRenderPass");
    if (!next) return;
    next(device, pass, allocator);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.renderpass_destroyed(pass); });
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateFramebuffer(VkDevice device, const VkFramebufferCreateInfo* info, const VkAllocationCallbacks* allocator, VkFramebuffer* framebuffer) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateFramebuffer>(state, "vkCreateFramebuffer");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, info, allocator, framebuffer);
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.framebuffer_created(*framebuffer, *info); });
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkDestroyFramebuffer(VkDevice device, VkFramebuffer framebuffer, const VkAllocationCallbacks* allocator) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkDestroyFramebuffer>(state, "vkDestroyFramebuffer");
    if (!next) return;
    next(device, framebuffer, allocator);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.framebuffer_destroyed(framebuffer); });
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo* info, const VkAllocationCallbacks* allocator, VkShaderModule* module) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateShaderModule>(state, "vkCreateShaderModule");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const evrm::NativePlayerLightShader player_light(info,state&&state->remove_player_light);
    const auto* effective=player_light.info();
    const auto result = next(device, effective, allocator, module);
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.shader_created(*module, *effective); });
    if (result == VK_SUCCESS) observe_native(state, [&](evrm::NativeState& native) { native.shader_created(*module,*effective); });
    if(result==VK_SUCCESS&&state->native)if(auto* clips=state->native->clipping())clips->shader_created(*module,*effective);
    if(result==VK_SUCCESS&&player_light.changed()&&!state->player_light_noticed.exchange(true))
        evrm::log_event("player-light.suppressed source=base-player-vfx constant=zero");
#ifdef EVRM_DEV_HELPER
    if(result==VK_SUCCESS&&effective&&module){evrm::DevResourceFact fact;fact.kind=evrm::DevResourceKind::Shader;fact.size_known=true;fact.bytes=effective->codeSize;
        if(state->native&&state->native->state().dev_shader_fingerprint(*module,fact.signature))fact.signature_kind=1;
        evrm::dev_helper_resource_created(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)),std::uint64_t(reinterpret_cast<std::uintptr_t>(*module)),fact);}
#endif
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkDestroyShaderModule(VkDevice device, VkShaderModule module, const VkAllocationCallbacks* allocator) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkDestroyShaderModule>(state, "vkDestroyShaderModule");
    if (!next) return;
#ifdef EVRM_DEV_HELPER
    evrm::dev_helper_resource_retired(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)),std::uint64_t(reinterpret_cast<std::uintptr_t>(module)),evrm::DevResourceKind::Shader);
#endif
    next(device, module, allocator);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.shader_destroyed(module); });
    observe_native(state, [&](evrm::NativeState& native) { native.shader_destroyed(module); });
    if(state->native)if(auto* clips=state->native->clipping())clips->shader_destroyed(module);
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* allocator, VkPipeline* pipelines) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkCreateGraphicsPipelines>(state, "vkCreateGraphicsPipelines");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(device, cache, count, infos, allocator, pipelines);
#ifdef EVRM_DEV_HELPER
    if(infos&&pipelines&&count<=4096)for(std::uint32_t n=0;n<count;++n)if(pipelines[n]){evrm::DevResourceFact fact;fact.kind=evrm::DevResourceKind::Pipeline;fact.usage=infos[n].flags;
        if(evrm::dev_shader_stage_signature(infos[n].stageCount,infos[n].pStages,[&](VkShaderModule module,auto& hash){return state->native&&state->native->state().dev_shader_fingerprint(module,hash);},fact.signature))fact.signature_kind=2;
        evrm::dev_helper_resource_created(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)),std::uint64_t(reinterpret_cast<std::uintptr_t>(pipelines[n])),fact);}
#endif
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.pipelines_created(count, infos, pipelines); });
    if (infos && pipelines) observe_native(state, [&](evrm::NativeState& native) { native.graphics_pipelines_created(count,infos,pipelines); });
    if(result==VK_SUCCESS&&infos&&pipelines&&state->native)if(auto* clips=state->native->clipping())clips->graphics_pipelines_created(count,infos,pipelines);
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkDestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks* allocator) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkDestroyPipeline>(state, "vkDestroyPipeline");
    if (!next) return;
    std::unique_lock<std::mutex> source_guard;if(state->native)source_guard=state->native->native_source_guard();
#ifdef EVRM_DEV_HELPER
    evrm::dev_helper_resource_retired(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)),std::uint64_t(reinterpret_cast<std::uintptr_t>(pipeline)),evrm::DevResourceKind::Pipeline);
#endif
    next(device, pipeline, allocator);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.pipeline_destroyed(pipeline); });
    observe_native(state, [&](evrm::NativeState& native) { native.pipeline_destroyed(pipeline); });
    if(state->native)if(auto* clips=state->native->clipping())clips->pipeline_destroyed(pipeline);
}
EVRM_EXPORT VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice device,VkPipelineCache cache,uint32_t count,const VkComputePipelineCreateInfo* infos,const VkAllocationCallbacks* allocator,VkPipeline* pipelines) {
    const auto state=device_state(device);
    const auto next=device_proc<PFN_vkCreateComputePipelines>(state,"vkCreateComputePipelines");
    if(!next)return VK_ERROR_INITIALIZATION_FAILED;
    const auto result=next(device,cache,count,infos,allocator,pipelines);
#ifdef EVRM_DEV_HELPER
    if(infos&&pipelines&&count<=4096)for(std::uint32_t n=0;n<count;++n)if(pipelines[n]){evrm::DevResourceFact fact;fact.kind=evrm::DevResourceKind::Pipeline;fact.usage=infos[n].flags;
        if(evrm::dev_shader_stage_signature(1,&infos[n].stage,[&](VkShaderModule module,auto& hash){return state->native&&state->native->state().dev_shader_fingerprint(module,hash);},fact.signature))fact.signature_kind=2;
        evrm::dev_helper_resource_created(std::uint64_t(reinterpret_cast<std::uintptr_t>(device)),std::uint64_t(reinterpret_cast<std::uintptr_t>(pipelines[n])),fact);}
#endif
    // A failed batch may still return successfully created non-null pipelines.
    if(infos&&pipelines)observe_graphics(state,[&](evrm::GraphicsState& graphics){graphics.compute_pipelines_created(count,infos,pipelines);});
    if(infos&&pipelines)observe_native(state,[&](evrm::NativeState& native){native.compute_pipelines_created(count,infos,pipelines);});
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer command, const VkCommandBufferBeginInfo* info) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkBeginCommandBuffer>(state, "vkBeginCommandBuffer");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(command, info);
#ifdef EVRM_DEV_HELPER
    if(result==VK_SUCCESS)evrm::dev_helper_command_begin(state->handle,command);else evrm::dev_helper_command_reset(command);
#endif
    if (info && state->deferred) state->deferred->command_begin(command, *info, result);
    if (result == VK_SUCCESS && state->native && info) state->native->command_begin(command,*info);
    if (result == VK_SUCCESS) {
        observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.command_begin(command); });
        observe(state, [&](evrm::GpuProbe& probe) { probe.command_begin(command); });
    }
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer command, VkCommandBufferResetFlags flags) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkResetCommandBuffer>(state, "vkResetCommandBuffer");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = next(command, flags);
#ifdef EVRM_DEV_HELPER
    if(result==VK_SUCCESS)evrm::dev_helper_command_reset(command);
#endif
    if (state->deferred) state->deferred->command_reset(command, result);
    if (result == VK_SUCCESS && state->native) state->native->command_reset(command);
    if (result == VK_SUCCESS) {
        observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.command_begin(command); });
        observe(state, [&](evrm::GpuProbe& probe) { probe.command_begin(command); });
    }
    return result;
}
EVRM_EXPORT void VKAPI_CALL vkFreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count, const VkCommandBuffer* commands) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkFreeCommandBuffers>(state, "vkFreeCommandBuffers");
    if (!next) return;
#ifdef EVRM_DEV_HELPER
    if(commands&&count<=4096)for(std::uint32_t n=0;n<count;++n)evrm::dev_helper_command_retired(commands[n]);
#endif
    next(device, pool, count, commands);
    if (state->deferred) state->deferred->command_freed(count, commands);
    if (state->native) state->native->command_freed(count,commands);
    observe_native(state,[&](evrm::NativeState& native){native.cube_freed(count,commands);});
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.command_freed(count, commands); });
    observe(state, [&](evrm::GpuProbe& probe) { probe.command_freed(count, commands); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdBeginRenderPass(VkCommandBuffer command, const VkRenderPassBeginInfo* info, VkSubpassContents contents) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdBeginRenderPass>(state, "vkCmdBeginRenderPass");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, info, contents);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.begin_pass(command, *info); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdBeginRenderPass2(VkCommandBuffer command, const VkRenderPassBeginInfo* info, const VkSubpassBeginInfo* begin) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdBeginRenderPass2>(state, "vkCmdBeginRenderPass2");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, info, begin);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.begin_pass(command, *info); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdBeginRenderPass2KHR(VkCommandBuffer command, const VkRenderPassBeginInfo* info, const VkSubpassBeginInfo* begin) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdBeginRenderPass2KHR>(state, "vkCmdBeginRenderPass2KHR");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, info, begin);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.begin_pass(command, *info); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdEndRenderPass(VkCommandBuffer command) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdEndRenderPass>(state, "vkCmdEndRenderPass");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.end_pass(command); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdEndRenderPass2(VkCommandBuffer command, const VkSubpassEndInfo* end) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdEndRenderPass2>(state, "vkCmdEndRenderPass2");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, end);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.end_pass(command); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdEndRenderPass2KHR(VkCommandBuffer command, const VkSubpassEndInfo* end) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdEndRenderPass2KHR>(state, "vkCmdEndRenderPass2KHR");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, end);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.end_pass(command); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdBeginRendering(VkCommandBuffer command, const VkRenderingInfo* info) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdBeginRendering>(state, "vkCmdBeginRendering");
    if (!next) return;
    native_begin_rendering(state, command, info, next);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.begin_rendering(command, *info); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdBeginRenderingKHR(VkCommandBuffer command, const VkRenderingInfo* info) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdBeginRenderingKHR>(state, "vkCmdBeginRenderingKHR");
    if (!next) return;
    native_begin_rendering(state, command, info, next);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.begin_rendering(command, *info); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdEndRendering(VkCommandBuffer command) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdEndRendering>(state, "vkCmdEndRendering");
    if (!next) return;
    native_before_command(state, command);
    if (state->native) state->native->before_end_rendering(command);
    next(command);
    if (state->deferred) state->deferred->rendering_ended(command);
    if(state->native&&state->deferred&&state->native->pose_capture_boundary(command))
        if(const auto family=state->deferred->pose_copy_family(command))observe(state,[&](evrm::GpuProbe& probe){probe.capture_inline(command,*family);});
    if (state->native) state->native->end_rendering(command);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.end_rendering(command); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdEndRenderingKHR(VkCommandBuffer command) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdEndRenderingKHR>(state, "vkCmdEndRenderingKHR");
    if (!next) return;
    native_before_command(state, command);
    if (state->native) state->native->before_end_rendering(command);
    next(command);
    if (state->deferred) state->deferred->rendering_ended(command);
    if(state->native&&state->deferred&&state->native->pose_capture_boundary(command))
        if(const auto family=state->deferred->pose_copy_family(command))observe(state,[&](evrm::GpuProbe& probe){probe.capture_inline(command,*family);});
    if (state->native) state->native->end_rendering(command);
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.end_rendering(command); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdSetViewport(VkCommandBuffer command, uint32_t first, uint32_t count, const VkViewport* values) {
    const auto state=device_state(command);
    const auto next=device_proc<PFN_vkCmdSetViewport>(state,"vkCmdSetViewport");
    if(!next)return;
    native_before_forwarded_command(state,command,"vkCmdSetViewport");
    next(command,first,count,values);
    observe_native(state,[&](evrm::NativeState& native){native.viewports_set(command,first,count,values);});
}
EVRM_EXPORT void VKAPI_CALL vkCmdSetScissor(VkCommandBuffer command, uint32_t first, uint32_t count, const VkRect2D* values) {
    const auto state=device_state(command);
    const auto next=device_proc<PFN_vkCmdSetScissor>(state,"vkCmdSetScissor");
    if(!next)return;
    native_before_forwarded_command(state,command,"vkCmdSetScissor");
    next(command,first,count,values);
    observe_native(state,[&](evrm::NativeState& native){native.scissors_set(command,first,count,values);});
}
EVRM_EXPORT void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer command, VkPipelineBindPoint point, VkPipeline pipeline) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdBindPipeline>(state, "vkCmdBindPipeline");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::independent_state);
    next(command, point, pipeline);
    observe_native(state,[&](evrm::NativeState& native){native.pipeline_bound(command,point,pipeline);});
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.pipeline_bound(command, point, pipeline); });
    if(point==VK_PIPELINE_BIND_POINT_GRAPHICS) {
        bool model=false;VkPipelineLayout layout{};observe_graphics(state,[&](evrm::GraphicsState& graphics){model=graphics.model_pipeline(pipeline);layout=graphics.pipeline_layout(pipeline);});
        observe(state,[&](evrm::GpuProbe& probe){probe.pipeline_bound(command,model,layout);});
    }else if(point==VK_PIPELINE_BIND_POINT_COMPUTE) {
        bool anchor=false;VkPipelineLayout layout{};
        observe_graphics(state,[&](evrm::GraphicsState& graphics){anchor=graphics.player_anchor_pipeline(pipeline);layout=graphics.pipeline_layout(pipeline);});
        observe(state,[&](evrm::GpuProbe& probe){probe.compute_pipeline_bound(command,anchor,layout);});
    }
}
EVRM_EXPORT void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer commandBuffer, VkPipelineLayout layout, VkShaderStageFlags stageFlags, uint32_t offset, uint32_t size, const void* pValues) {
    const auto state = device_state(commandBuffer);
    const auto next = device_proc<PFN_vkCmdPushConstants>(state, "vkCmdPushConstants");
    if (!next) return;
    native_before_forwarded_command(state, commandBuffer, "vkCmdPushConstants",true);
    next(commandBuffer, layout, stageFlags, offset, size, pValues);
    observe_native(state,[&](evrm::NativeState& native){native.push_constants(commandBuffer,layout,stageFlags,offset,size,pValues);});
}

EVRM_EXPORT void VKAPI_CALL vkCmdDispatch(VkCommandBuffer command,uint32_t x,uint32_t y,uint32_t z) {
    const auto state=device_state(command);const auto next=device_proc<PFN_vkCmdDispatch>(state,"vkCmdDispatch");if(!next)return;
    native_before_command(state, command);
    next(command,x,y,z);
    EVRM_DEV_RECORD(command,true);
    observe_native(state,[&](evrm::NativeState& native){native.dispatch_observed(command,true,x,y,z);});
    const auto family=state->deferred?state->deferred->pose_copy_family(command):std::optional<std::uint32_t>{};
    if(state->native&&x&&y&&z)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.dispatch(command,true,x,y,z,family.value_or(UINT32_MAX));});
    observe(state,[&](evrm::GpuProbe& probe){probe.compute_dispatched(command,x,y,z);});
}
EVRM_EXPORT void VKAPI_CALL vkCmdDispatchIndirect(VkCommandBuffer command,VkBuffer buffer,VkDeviceSize offset) {
    const auto state=device_state(command);const auto next=device_proc<PFN_vkCmdDispatchIndirect>(state,"vkCmdDispatchIndirect");if(!next)return;
    native_before_command(state, command);
    next(command,buffer,offset);
    EVRM_DEV_RECORD(command,true);
    observe_native(state,[&](evrm::NativeState& native){native.dispatch_observed(command,false,0,0,0,buffer,offset);});
    const auto family=state->deferred?state->deferred->pose_copy_family(command):std::optional<std::uint32_t>{};
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.dispatch(command,false,0,0,0,family.value_or(UINT32_MAX));});
    observe(state,[&](evrm::GpuProbe& probe){probe.compute_dispatch_unsupported(command);});
}
#define EVRM_DISPATCH_BASE_HOOK(name) \
EVRM_EXPORT void VKAPI_CALL name(VkCommandBuffer command,uint32_t bx,uint32_t by,uint32_t bz,uint32_t x,uint32_t y,uint32_t z) { \
    const auto state=device_state(command);const auto next=device_proc<PFN_##name>(state,#name);if(!next)return; \
    native_before_command(state, command); \
    next(command,bx,by,bz,x,y,z); \
    EVRM_DEV_RECORD(command,true); \
    observe_native(state,[&](evrm::NativeState& native){native.dispatch_observed(command,!(bx||by||bz),x,y,z);}); \
    if(state->native&&x&&y&&z)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.dispatch(command,!(bx||by||bz),x,y,z);}); \
    observe(state,[&](evrm::GpuProbe& probe){if(bx||by||bz)probe.compute_dispatch_unsupported(command);else probe.compute_dispatched(command,x,y,z);}); \
}
EVRM_DISPATCH_BASE_HOOK(vkCmdDispatchBase)
EVRM_DISPATCH_BASE_HOOK(vkCmdDispatchBaseKHR)
#undef EVRM_DISPATCH_BASE_HOOK
EVRM_EXPORT void VKAPI_CALL vkCmdDrawIndexedIndirect(VkCommandBuffer command,VkBuffer buffer,VkDeviceSize offset,uint32_t count,uint32_t stride) {
    const auto state=device_state(command);const auto next=device_proc<PFN_vkCmdDrawIndexedIndirect>(state,"vkCmdDrawIndexedIndirect");if(!next)return;
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.unsupported_draw(command);});
    native_before_command(state, command, evrm::DeferredRenderingCommand::candidate_draw,false,"vkCmdDrawIndexedIndirect");
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.before_native_draw(command);});
    next(command,buffer,offset,count,stride);
    EVRM_DEV_RECORD(command,false);
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.after_native_draw(command);});
    observe(state,[&](evrm::GpuProbe& probe){probe.draw_indexed_indirect(command,buffer,offset,count,stride);});
}
#define EVRM_DRAW_COUNT_HOOK(name) \
EVRM_EXPORT void VKAPI_CALL name(VkCommandBuffer command,VkBuffer buffer,VkDeviceSize offset,VkBuffer count_buffer,VkDeviceSize count_offset,uint32_t count,uint32_t stride) { \
    const auto state=device_state(command);const auto next=device_proc<PFN_##name>(state,#name);if(!next)return; \
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.draw(command,buffer,offset,count_buffer,count_offset,count,stride);}); \
    native_before_command(state, command, evrm::DeferredRenderingCommand::candidate_draw,false,#name); \
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.render_current(command);native.before_native_draw(command);}); \
    next(command,buffer,offset,count_buffer,count_offset,count,stride); \
    EVRM_DEV_RECORD(command,false); \
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.after_native_draw(command);}); \
    observe(state,[&](evrm::GpuProbe& probe){probe.draw_indexed_indirect(command,buffer,offset,count,stride,count_buffer,count_offset);}); \
}
EVRM_DRAW_COUNT_HOOK(vkCmdDrawIndexedIndirectCount)
EVRM_DRAW_COUNT_HOOK(vkCmdDrawIndexedIndirectCountKHR)
EVRM_DRAW_COUNT_HOOK(vkCmdDrawIndexedIndirectCountAMD)
#undef EVRM_DRAW_COUNT_HOOK
EVRM_EXPORT void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer command, VkPipelineStageFlags source, VkPipelineStageFlags destination, VkDependencyFlags flags, uint32_t memory_count, const VkMemoryBarrier* memory, uint32_t buffer_count, const VkBufferMemoryBarrier* buffers, uint32_t image_count, const VkImageMemoryBarrier* images) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdPipelineBarrier>(state, "vkCmdPipelineBarrier");
    if (!next) return;
    native_before_command(state, command);
    next(command, source, destination, flags, memory_count, memory, buffer_count, buffers, image_count, images);
    observe_native(state,[&](evrm::NativeState& native){native.cube_barriers(command,source,destination,flags,image_count,images);});
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.barriers(command,source,destination,flags,memory_count,memory,buffer_count,buffers,image_count,images);});
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.barriers(command, image_count, images); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdPipelineBarrier2(VkCommandBuffer command, const VkDependencyInfo* info) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdPipelineBarrier2>(state, "vkCmdPipelineBarrier2");
    if (!next) return;
    native_before_command(state, command);
    next(command, info);
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.barriers2(command,info);});
    observe_native(state,[&](evrm::NativeState& native){native.cube_barriers2(command,info);});
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.barriers2(command, *info); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdPipelineBarrier2KHR(VkCommandBuffer command, const VkDependencyInfo* info) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdPipelineBarrier2KHR>(state, "vkCmdPipelineBarrier2KHR");
    if (!next) return;
    native_before_command(state, command);
    next(command, info);
    if(state->native)timed_native(state,evrm::RuntimeHookKind::NativeWork,[&](auto& native){native.barriers2(command,info);});
    observe_native(state,[&](evrm::NativeState& native){native.cube_barriers2(command,info);});
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.barriers2(command, *info); });
}
EVRM_EXPORT void VKAPI_CALL vkCmdExecuteCommands(VkCommandBuffer command, uint32_t count, const VkCommandBuffer* children) {
    const auto state = device_state(command);
    const auto next = device_proc<PFN_vkCmdExecuteCommands>(state, "vkCmdExecuteCommands");
    if (!next) return;
    native_before_command(state, command, evrm::DeferredRenderingCommand::other, true);
    next(command, count, children);
    observe_native(state,[&](evrm::NativeState& native){native.cube_executed(count,children);});
#ifdef EVRM_DEV_HELPER
    evrm::dev_helper_execute_commands(command,count,children);
#endif
    observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.execute(command, count, children); });
    observe(state, [&](evrm::GpuProbe& probe) { probe.execute(command, count, children); });
}
EVRM_EXPORT VkResult VKAPI_CALL vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    const auto state = device_state(queue);
    const auto next = device_proc<PFN_vkQueueSubmit>(state, "vkQueueSubmit");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto mutex = queue_mutex(state, queue);
    std::lock_guard<std::recursive_mutex> queue_guard(*mutex);
    EVRM_DEV_CAPTURE_SUBMIT(count,submits);
    observe_native(state,[&](evrm::NativeState& native){native.cube_before_submit(count,submits);});
    if(state->native){const auto gate=timed_native(state,evrm::RuntimeHookKind::NativeSubmit,[&](auto& native){return native.before_submit(queue,count,submits);});if(gate!=VK_SUCCESS){EVRM_DEV_SUBMIT_RESULT(gate);return gate;}}
    const auto result = state->native&&state->probe?
        state->probe->submit_async(queue,count,submits,fence,next,state->native->state().buffer_epoch()):next(queue,count,submits,fence);
    EVRM_DEV_SUBMIT_RESULT(result);
    if(state->native)state->native->submission_result(queue,result);
    observe_native(state,[&](evrm::NativeState& native){native.cube_submitted(queue,count,submits,result,fence);});
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.submitted(queue, count, submits); });
    if (result == VK_SUCCESS) observe(state, [&](evrm::GpuProbe& probe) { probe.submitted(queue,count, submits); });
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkQueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence) {
    const auto state = device_state(queue);
    const auto next = device_proc<PFN_vkQueueSubmit2>(state, "vkQueueSubmit2");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto mutex = queue_mutex(state, queue);
    std::lock_guard<std::recursive_mutex> queue_guard(*mutex);
    EVRM_DEV_CAPTURE_SUBMIT(count,submits);
    observe_native(state,[&](evrm::NativeState& native){native.cube_submitted2(count,submits);});
    if(state->native){const auto gate=timed_native(state,evrm::RuntimeHookKind::NativeSubmit,[&](auto& native){return native.before_submit2(queue,count,submits);});if(gate!=VK_SUCCESS){EVRM_DEV_SUBMIT_RESULT(gate);return gate;}}
    const auto result = next(queue, count, submits, fence);
    EVRM_DEV_SUBMIT_RESULT(result);
    if(state->native&&state->probe)state->probe->inline_submitted2(queue,count,submits,result,state->native->state().buffer_epoch());
    if(state->native)state->native->submission_result(queue,result);
    observe_native(state,[&](evrm::NativeState& native){native.cube_submitted2(count,submits);});
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.submitted2(queue, count, submits); });
    if (result == VK_SUCCESS) observe(state, [&](evrm::GpuProbe& probe) { probe.submitted2(queue,count, submits); });
    return result;
}
EVRM_EXPORT VkResult VKAPI_CALL vkQueueSubmit2KHR(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence) {
    const auto state = device_state(queue);
    const auto next = device_proc<PFN_vkQueueSubmit2KHR>(state, "vkQueueSubmit2KHR");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto mutex = queue_mutex(state, queue);
    std::lock_guard<std::recursive_mutex> queue_guard(*mutex);
    EVRM_DEV_CAPTURE_SUBMIT(count,submits);
    observe_native(state,[&](evrm::NativeState& native){native.cube_submitted2(count,submits);});
    if(state->native){const auto gate=timed_native(state,evrm::RuntimeHookKind::NativeSubmit,[&](auto& native){return native.before_submit2(queue,count,submits);});if(gate!=VK_SUCCESS){EVRM_DEV_SUBMIT_RESULT(gate);return gate;}}
    const auto result = next(queue, count, submits, fence);
    EVRM_DEV_SUBMIT_RESULT(result);
    if(state->native&&state->probe)state->probe->inline_submitted2(queue,count,submits,result,state->native->state().buffer_epoch());
    if(state->native)state->native->submission_result(queue,result);
    observe_native(state,[&](evrm::NativeState& native){native.cube_submitted2(count,submits);});
    if (result == VK_SUCCESS) observe_graphics(state, [&](evrm::GraphicsState& graphics) { graphics.submitted2(queue, count, submits); });
    if (result == VK_SUCCESS) observe(state, [&](evrm::GpuProbe& probe) { probe.submitted2(queue,count, submits); });
    return result;
}

EVRM_EXPORT VkResult VKAPI_CALL vkQueueBindSparse(VkQueue queue, uint32_t count, const VkBindSparseInfo* infos, VkFence fence) {
    const auto state = device_state(queue);
    const auto next = device_proc<PFN_vkQueueBindSparse>(state, "vkQueueBindSparse");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    const auto mutex = queue_mutex(state, queue);
    std::lock_guard<std::recursive_mutex> queue_guard(*mutex);
    std::unique_lock<std::mutex> source_guard;if(state->native)source_guard=state->native->native_source_guard();
    if(count&&state->native)if(auto* memory=state->native->image_memory()){
        static std::atomic_flag sparse_notice=ATOMIC_FLAG_INIT;
        if(!sparse_notice.test_and_set(std::memory_order_relaxed))try{
            const auto diagnostic=memory->diagnostic(VK_NULL_HANDLE);
            evrm::log_event("native-image-backing.sparse-observed count="+std::to_string(count)+
                " registryObserved="+std::to_string(diagnostic.observed)+" registryDisabledBefore="+std::to_string(diagnostic.disabled)+
                " registryCounts="+std::to_string(diagnostic.allocations)+","+std::to_string(diagnostic.images)+","+std::to_string(diagnostic.buffers));
        }catch(...){}
        memory->disable();
    }
    return next(queue, count, infos, fence);
}
EVRM_EXPORT VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice device) {
    const auto state = device_state(device);
    const auto next = device_proc<PFN_vkDeviceWaitIdle>(state, "vkDeviceWaitIdle");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    AllQueueLocks queues(state);
    const auto result=next(device);
    observe_native(state,[&](evrm::NativeState& native){native.cube_queue_idle(VK_NULL_HANDLE,result);});
    return result;
}


