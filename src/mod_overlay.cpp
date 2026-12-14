#define VK_NO_PROTOTYPES
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "mod_overlay.hpp"
#include "avatar_runtime.hpp"
#include "mod_menu_gpu.hpp"
#include "debug_report_service.hpp"
#include "mod_settings_service.hpp"
#include "mod_present_lease.hpp"
#include "runtime_log.hpp"
#include <array>
#include <chrono>
#include <map>
#include <mutex>
#include <cstring>
#include <stdexcept>
#include <atomic>
namespace evrm {
namespace {
template<class T>T info(VkStructureType type){T value{};value.sType=type;return value;}
void check(VkResult result){if(result!=VK_SUCCESS)throw std::runtime_error("menu presentation unavailable");}
// draw_fence, drawn: draw-fence route only. The fence of a menu submission not
// yet known finished, and whether the image carries a finished menu frame that
// a retried Present still has to report.
struct ImageLease {ModPresentLease ownership;VkFence own_fence{},present_fence{},draw_fence{};bool borrowed=false,prefix_retry=false,drawn=false;};
struct Swapchain {
    SwapchainState source;HWND window=nullptr;std::array<ImageLease,16> images{};bool disabled=false,attached=false;std::uint64_t admission=0;std::uint32_t close_reasons=0;
    VkQueue queue{};std::uint32_t family=UINT32_MAX;std::unique_ptr<ModMenuGpu> gpu;
    ModPresentWait wait;ModPresentCounts counts;std::uint64_t counted_since=0;
};
std::uint64_t elapsed_ns(std::chrono::steady_clock::time_point started)noexcept {
    const auto spent=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count();
    return spent>0?std::uint64_t(spent):0;
}
struct PresentChain {
    bool valid=true;const VkSwapchainPresentFenceInfoKHR* fence=nullptr;
};
PresentChain inspect_present(const VkPresentInfoKHR& present)noexcept {
    PresentChain result;auto* next=static_cast<const VkBaseInStructure*>(present.pNext);unsigned count=0;
    while(next&&count++<64){
        if(next->sType==VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR){if(result.fence){result.valid=false;break;}
            result.fence=reinterpret_cast<const VkSwapchainPresentFenceInfoKHR*>(next);
            if(result.fence->swapchainCount!=1||!result.fence->pFences){result.valid=false;break;}}
        if(next->sType==VK_STRUCTURE_TYPE_PRESENT_REGIONS_KHR||next->sType==VK_STRUCTURE_TYPE_DEVICE_GROUP_PRESENT_INFO_KHR)result.valid=false;
        next=next->pNext;
    }
    if(next)result.valid=false;
    return result;
}
}
bool mod_menu_device_supported(const VkDeviceCreateInfo& create)noexcept {
    bool extension=false;
    for(unsigned n=0;n<create.enabledExtensionCount;++n)if(create.ppEnabledExtensionNames&&create.ppEnabledExtensionNames[n]&&
        (!std::strcmp(create.ppEnabledExtensionNames[n],"VK_KHR_swapchain_maintenance1")||!std::strcmp(create.ppEnabledExtensionNames[n],"VK_EXT_swapchain_maintenance1")))extension=true;
    if(!extension)return false;
    const auto* next=static_cast<const VkBaseInStructure*>(create.pNext);
    for(unsigned n=0;next&&n<128;++n,next=next->pNext)if(next->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR)
        return reinterpret_cast<const VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR*>(next)->swapchainMaintenance1==VK_TRUE;
    return false;
}
const VkPresentInfoKHR* ModOverlayPresentation::view()const noexcept {
    if(inserted){present.waitSemaphoreCount=1;present.pWaitSemaphores=&wait;
        if(private_fence){fence_info.pFences=&present_fence;present.pNext=&fence_info;}}
    return &present;
}
struct ModOverlay::Impl {
    VkInstance instance{};VkPhysicalDevice physical{};VkDevice device{};PFN_vkGetInstanceProcAddr gipa{};PFN_vkGetDeviceProcAddr gdpa{};PFN_vkSetDeviceLoaderData loader{};
    bool enabled=false,expanded=false,uncertain=false;VkImageLayout layout{};std::mutex mutex;ModMenuPlacement placement;
    std::atomic<bool> fence_watch{false};
    std::atomic<bool> reporting_menu_open{false};
    bool present_fences=true;std::uint32_t rejections=0;
    std::array<VkQueueFlags,64> families{};std::map<VkSwapchainKHR,std::unique_ptr<Swapchain>> swaps;
    template<class F>F fn(const char* name){return reinterpret_cast<F>(gdpa(device,name));}
    void refresh(ImageLease& image){
        if(!image.ownership.waiting_present()||!image.present_fence)return;
        const auto result=fn<PFN_vkGetFenceStatus>("vkGetFenceStatus")(device,image.present_fence);
        if(result==VK_SUCCESS){image.ownership.fence_complete();image.present_fence=VK_NULL_HANDLE;image.borrowed=false;}
        else if(result==VK_ERROR_DEVICE_LOST)image.ownership.device_lost();
        else if(result!=VK_NOT_READY){image.ownership.uncertain();uncertain=true;}
    }
    // One present with the menu open: it gets a fresh wait budget and is counted.
    void count_frame(Swapchain& state)noexcept {
        if(!state.counts.frames)state.counted_since=GetTickCount64();
        ++state.counts.frames;state.wait.frame();
    }
    // One line of counts when the menu closes, and at most one every five
    // seconds while it stays open.
    void report(Swapchain& state,bool closing)noexcept {
        if(!state.counts.frames||(!closing&&GetTickCount64()-state.counted_since<5000))return;
        const auto counts=state.counts;state.counts={};
        log_event_lazy([&]{return counts.line();});
    }
    void settle(Swapchain& state,bool image,bool completed,std::uint64_t spent)noexcept {
        const bool rested=state.wait.resting();
        state.wait.waited(completed,spent);state.counts.waited(image,completed,spent);
        if(!rested&&state.wait.resting())++state.counts.rests;
    }
    // This image's last present with the panel is not reported finished yet.
    // Give it what is left of this present's wait budget instead of showing the
    // frame without the panel. Results are handled as refresh handles them; a
    // wait that runs out changes nothing, and the caller skips the frame.
    void await(Swapchain& state,ImageLease& image){
        const auto budget=state.wait.budget();
        if(!budget||!image.ownership.waiting_present()||!image.present_fence)return;
        const auto started=std::chrono::steady_clock::now();
        const auto result=fn<PFN_vkWaitForFences>("vkWaitForFences")(device,1,&image.present_fence,VK_TRUE,budget);
        const auto spent=elapsed_ns(started);
        if(result==VK_SUCCESS){image.ownership.fence_complete();image.present_fence=VK_NULL_HANDLE;image.borrowed=false;}
        else if(result==VK_ERROR_DEVICE_LOST)image.ownership.device_lost();
        else if(result!=VK_TIMEOUT){image.ownership.uncertain();uncertain=true;}
        if(result==VK_SUCCESS||result==VK_TIMEOUT)settle(state,true,result==VK_SUCCESS,spent);
    }
    void close(Swapchain& state,unsigned reason,const char* event)noexcept {
        reporting_menu_open.store(false,std::memory_order_relaxed);
        if(state.admission){
            const auto bit=std::uint32_t(1)<<reason;
            if(!(state.close_reasons&bit)&&mod_input_admission(state.window)==state.admission&&mod_input_open(state.window)){state.close_reasons|=bit;log_event(event);}
            mod_input_request_close(state.window,state.admission);
        }
    }
    void drain_unpresented(Swapchain& state,unsigned index){
        auto& image=state.images[index];if(!image.ownership.retry_present()||!state.gpu)return;
        check(fn<PFN_vkResetFences>("vkResetFences")(device,1,&image.own_fence));const auto semaphore=state.gpu->completion(index);
        const VkPipelineStageFlags stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;auto submit=info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);submit.waitSemaphoreCount=1;submit.pWaitSemaphores=&semaphore;submit.pWaitDstStageMask=&stage;
        const auto queued=fn<PFN_vkQueueSubmit>("vkQueueSubmit")(state.queue,1,&submit,image.own_fence);
        if(queued==VK_ERROR_DEVICE_LOST){image.ownership.device_lost();return;}
        check(queued);const auto result=fn<PFN_vkWaitForFences>("vkWaitForFences")(device,1,&image.own_fence,VK_TRUE,UINT64_MAX);
        if(result==VK_ERROR_DEVICE_LOST)image.ownership.device_lost();else{check(result);image.ownership.drained();}
    }
    bool retire(Swapchain& state)noexcept {
        report(state,true);
        if(state.gpu)state.gpu->report_invalidated();
        if(state.admission){if(mod_input_admission(state.window)==state.admission&&mod_input_open(state.window))log_event("mod-menu.close.retired");mod_input_retire(state.window,state.admission);}
        bool safe=true;
        try{
            for(unsigned n=0;n<state.source.images.size();++n){auto& image=state.images[n];image.ownership.retire();
                if(image.ownership.waiting_present()&&image.present_fence){
                    const auto result=fn<PFN_vkWaitForFences>("vkWaitForFences")(device,1,&image.present_fence,VK_TRUE,UINT64_MAX);
                    if(result==VK_SUCCESS)image.ownership.fence_complete();else if(result==VK_ERROR_DEVICE_LOST)image.ownership.device_lost();else image.ownership.uncertain();
                }
                if(image.ownership.retry_present()&&state.gpu&&present_fences){
                    // Present OOM did not enqueue its wait. Drain the UI's own
                    // signal before releasing it; no application wait repeats.
                    drain_unpresented(state,n);
                }
                if(image.ownership.retry_present()&&!present_fences){
                    // A submission whose earlier wait failed. Nothing of it is
                    // released unless this wait establishes that it finished.
                    const auto result=image.draw_fence?fn<PFN_vkWaitForFences>("vkWaitForFences")(device,1,&image.draw_fence,VK_TRUE,UINT64_MAX):VK_ERROR_UNKNOWN;
                    if(result==VK_SUCCESS)image.ownership.draw_complete();else if(result==VK_ERROR_DEVICE_LOST)image.ownership.device_lost();else image.ownership.uncertain();
                }
                safe&=image.ownership.safe_to_release();
            }
            if(!safe){uncertain=true;return false;}
            // The draw-fence route never handed Present anything of the menu's,
            // so there is no presentation to declare complete.
            if(state.gpu){if(present_fences)state.gpu->presentation_complete();state.gpu.reset();}
            for(auto& image:state.images)if(image.own_fence){fn<PFN_vkDestroyFence>("vkDestroyFence")(device,image.own_fence,nullptr);image.own_fence=VK_NULL_HANDLE;}
            return true;
        }catch(...){uncertain=true;return false;}
    }
    // Draw-fence route, for devices without present fences. The menu's
    // submission has taken the application's waits and signals nothing for
    // Present, so Present is forwarded, without waits, only once that submission
    // is known finished. There is no deadline: with the waits consumed, the
    // frame cannot be let go early. If the wait fails, Present is not called
    // and its caller gets the failure; the lease stays submitted, so every later
    // present of this image comes back here with the waits already removed and
    // waits on the same fence again.
    void finish_draw(Swapchain& state,ImageLease& image,ModOverlayPresentation& output)noexcept {
        output.inserted=false;output.consumed=true;output.present.waitSemaphoreCount=0;output.present.pWaitSemaphores=nullptr;
        const auto result=image.draw_fence?fn<PFN_vkWaitForFences>("vkWaitForFences")(device,1,&image.draw_fence,VK_TRUE,UINT64_MAX):VK_ERROR_UNKNOWN;
        if(result!=VK_SUCCESS){output.stop=result<0?result:VK_ERROR_UNKNOWN;close(state,12,"mod-menu.close.draw-incomplete");return;}
        image.ownership.draw_complete();image.draw_fence=VK_NULL_HANDLE;image.prefix_retry=image.drawn=true;output.drawn=true;output.stop=VK_SUCCESS;
    }
    // An image of this swapchain still holds the fence of a draw not known
    // finished. That fence belongs to one of the renderer's slots, and the
    // renderer resets a slot's fence when it uses the slot again.
    bool unresolved_draw(const Swapchain& state)const noexcept {
        for(const auto& image:state.images)if(image.draw_fence)return true;
        return false;
    }
    // Why the menu cannot appear here: one line per reason for each device. It
    // is the only evidence when F8 does nothing and no menu opens to report it.
    void reject(unsigned reason,const char* event)noexcept {
        const auto bit=std::uint32_t(1)<<reason;if(rejections&bit)return;
        rejections|=bit;log_event(event);
    }
};
ModOverlay::ModOverlay(VkInstance instance,VkPhysicalDevice physical,VkDevice device,PFN_vkGetInstanceProcAddr gipa,PFN_vkGetDeviceProcAddr gdpa,PFN_vkSetDeviceLoaderData loader,bool enabled,VkImageLayout layout,bool present_fences):impl(std::make_unique<Impl>()){
    impl->present_fences=present_fences;impl->instance=instance;impl->physical=physical;impl->device=device;impl->gipa=gipa;impl->gdpa=gdpa;impl->loader=loader;impl->enabled=enabled;impl->layout=layout;
    const auto get=reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(instance,"vkGetPhysicalDeviceQueueFamilyProperties"));uint32_t count=0;if(!get)return;
    get(physical,&count,nullptr);if(count>impl->families.size())return;std::array<VkQueueFamilyProperties,64> properties{};get(physical,&count,properties.data());
    for(unsigned n=0;n<count;++n)impl->families[n]=properties[n].queueFlags;
}
ModOverlay::~ModOverlay(){
    if(!impl)return;
    std::lock_guard<std::mutex> guard(impl->mutex);bool safe=true;
    for(auto& item:impl->swaps)safe&=impl->retire(*item.second);
    if(!safe||impl->uncertain)impl.release();
}
void ModOverlay::swapchain_created(const SwapchainState& source,HWND window,OverlayShape shape)noexcept {
    try{std::lock_guard<std::mutex> guard(impl->mutex);
        if(!impl->enabled||impl->uncertain||!window||impl->swaps.size()>=8||source.images.empty()||source.images.size()>16){
            if(!impl->enabled){}
            else if(impl->uncertain)impl->reject(0,"mod-menu.rejected reason=overlay-uncertain");
            else if(!window)impl->reject(8,"mod-menu.rejected reason=no-window");
            else impl->reject(9,"mod-menu.rejected reason=swapchain-limits");
            return;}
        const auto format=source.format;const bool color=format==VK_FORMAT_R8G8B8A8_UNORM||format==VK_FORMAT_R8G8B8A8_SRGB||format==VK_FORMAT_B8G8R8A8_UNORM||format==VK_FORMAT_B8G8R8A8_SRGB;
        if(shape!=OverlayShape::Supported||!color||!(source.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)||!source.extent.width||!source.extent.height){
            if(shape==OverlayShape::Layers)impl->reject(1,"mod-menu.rejected reason=swapchain-layers");
            else if(shape==OverlayShape::Protected)impl->reject(10,"mod-menu.rejected reason=swapchain-protected");
            else if(shape==OverlayShape::ColorSpace)impl->reject(11,"mod-menu.rejected reason=swapchain-colorspace");
            else if(shape==OverlayShape::Transform)impl->reject(12,"mod-menu.rejected reason=swapchain-transform");
            else if(!color)impl->reject(2,"mod-menu.rejected reason=swapchain-format");
            else if(!(source.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))impl->reject(3,"mod-menu.rejected reason=swapchain-usage");
            else impl->reject(13,"mod-menu.rejected reason=swapchain-extent");
            const auto token=mod_input_admission(window);if(token)mod_input_retire(window,token);return;}
        auto state=std::make_unique<Swapchain>();state->source=source;state->window=window;impl->swaps.emplace(source.swapchain,std::move(state));
    }catch(...){log_event("mod-menu.swapchain-unavailable");}
}
void ModOverlay::swapchain_destroyed(VkSwapchainKHR swapchain)noexcept {
    try{std::lock_guard<std::mutex> guard(impl->mutex);const auto found=impl->swaps.find(swapchain);if(found==impl->swaps.end())return;
        if(impl->retire(*found->second))impl->swaps.erase(found);
    }catch(...){}
}
#ifdef EVRM_DEV_HELPER
std::uint64_t ModOverlay::input_admission(VkSwapchainKHR swapchain)noexcept {
    try{if(!impl)return 0;std::lock_guard<std::mutex> guard(impl->mutex);
        const auto found=impl->swaps.find(swapchain);if(found==impl->swaps.end()||impl->uncertain)return 0;
        const auto& state=*found->second;return state.attached&&!state.disabled&&state.admission&&mod_input_admission(state.window)==state.admission?state.admission:0;
    }catch(...){return 0;}
}
#endif
void ModOverlay::acquired(VkSwapchainKHR swapchain,std::uint32_t index,VkResult result)noexcept {
    try{std::lock_guard<std::mutex> guard(impl->mutex);const auto found=impl->swaps.find(swapchain);
        if(found!=impl->swaps.end()&&index<found->second->source.images.size())found->second->images[index].ownership.acquired(result);
    }catch(...){}
}
bool ModOverlay::retries_present(const VkPresentInfoKHR& present)noexcept {
    try{std::lock_guard<std::mutex> guard(impl->mutex);if(!present.pSwapchains||!present.pImageIndices)return false;
        for(unsigned n=0;n<present.swapchainCount&&n<64;++n){const auto found=impl->swaps.find(present.pSwapchains[n]);
            if(found!=impl->swaps.end()&&present.pImageIndices[n]<found->second->source.images.size()){
                const auto& image=found->second->images[present.pImageIndices[n]];if(image.prefix_retry||image.ownership.retry_present())return true;}}
    }catch(...){}return false;
}
void ModOverlay::before_present(VkQueue queue,std::uint32_t family,const VkPresentInfoKHR& original,bool consumed,bool accessible,const ModMenuStatus& status,ModOverlayPresentation& output)noexcept {
    output={};output.present=original;output.consumed=consumed;if(consumed){output.present.waitSemaphoreCount=0;output.present.pWaitSemaphores=nullptr;}
    const bool any_retry=retries_present(original);
    try{
        std::lock_guard<std::mutex> guard(impl->mutex);
        try{
        if(original.swapchainCount!=1||!original.pSwapchains||!original.pImageIndices){for(auto& item:impl->swaps)impl->close(*item.second,0,"mod-menu.close.present-shape");if(any_retry)output.stop=VK_ERROR_UNKNOWN;return;}
        const auto found=impl->swaps.find(original.pSwapchains[0]);if(found==impl->swaps.end())return;auto& state=*found->second;
        const auto index=original.pImageIndices[0];if(index>=state.source.images.size())return;auto& image=state.images[index];
        const bool retry=image.ownership.retry_present();
        // A prior UI submission already consumed the application waits. Keep
        // an error result until every fallible retry preparation has succeeded.
        if(retry){output.stop=VK_ERROR_OUT_OF_HOST_MEMORY;output.consumed=true;output.present.waitSemaphoreCount=0;output.present.pWaitSemaphores=nullptr;}
        if(image.prefix_retry&&!retry){output.present.waitSemaphoreCount=0;output.present.pWaitSemaphores=nullptr;output.consumed=true;output.drawn=image.drawn;return;}
        // Draw-fence route: a submission not yet known finished. Nothing below
        // applies to it; in particular it must never reach Present by another way.
        if(retry&&!impl->present_fences){impl->finish_draw(state,image,output);return;}
        const auto chain=inspect_present(original);
        // Without the feature a present fence in the application's chain is not
        // valid usage, and this route has no use for one.
        const bool stray_fence=!impl->present_fences&&chain.fence;
        if(!retry&&(!chain.valid||stray_fence||state.disabled||impl->uncertain||family>=impl->families.size()||!(impl->families[family]&VK_QUEUE_GRAPHICS_BIT)||!accessible)){
            if(!chain.valid||stray_fence)impl->reject(4,"mod-menu.rejected reason=present-chain");
            else if(impl->uncertain)impl->reject(0,"mod-menu.rejected reason=overlay-uncertain");
            else if(state.disabled){}
            else if(family>=impl->families.size()||!(impl->families[family]&VK_QUEUE_GRAPHICS_BIT))impl->reject(5,"mod-menu.rejected reason=queue-family");
            else impl->reject(6,"mod-menu.rejected reason=image-access");
            impl->close(state,1,"mod-menu.close.ineligible-present");return;}
        if(!retry&&!state.attached){state.attached=mod_input_attach(state.window,&state.admission);if(!state.attached){state.disabled=true;impl->reject(7,"mod-menu.rejected reason=input-attach");return;}}
        if(!retry&&mod_input_admission(state.window)!=state.admission)return;
        if(!retry&&state.gpu&&status.report)state.gpu->poll_report(*status.report);
        if(!retry){const bool open=mod_input_open(state.window);impl->reporting_menu_open.store(open,std::memory_order_relaxed);
            if(!open){impl->report(state,true);return;}
            // Draw-fence route: no new menu frame while an earlier one is
            // unresolved. Drawing could bring its slot round again and reset the
            // fence its image still has to wait on. The menu closes until that
            // image's retry or retirement settles it; this present is left as
            // the game sent it.
            if(!impl->present_fences&&impl->unresolved_draw(state)){impl->close(state,13,"mod-menu.close.draw-unresolved");return;}
            impl->report(state,false);impl->count_frame(state);}
        if(!retry&&state.queue&&state.queue!=queue){if(state.gpu)state.gpu->report_invalidated();impl->close(state,2,"mod-menu.close.queue-changed");return;}
        impl->refresh(image);
        if(!retry)impl->await(state,image);
        if(!retry&&!image.ownership.can_draw(true)){
            if(!image.ownership.waiting_present())impl->close(state,3,"mod-menu.close.image-unavailable");else ++state.counts.skipped_image;
            return;}
        VkFence fence=chain.fence?chain.fence->pFences[0]:VK_NULL_HANDLE;
        const bool owned=!fence;
        if(owned&&chain.fence&&original.pNext!=chain.fence){
            if(retry){impl->drain_unpresented(state,index);output.present.waitSemaphoreCount=0;output.present.pWaitSemaphores=nullptr;output.consumed=true;output.stop=VK_SUCCESS;}
            impl->close(state,4,"mod-menu.close.fence-chain");return;}
        ModInputFrame input;bool have_input=false;
        if(!state.gpu){
            input=mod_input_drain(state.window);have_input=true;if(!input.open)return;
            state.queue=queue;state.family=family;
            // Present fences of our own exist only where Present accepts them.
            for(unsigned n=0;impl->present_fences&&n<state.source.images.size();++n){auto create=info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);check(impl->fn<PFN_vkCreateFence>("vkCreateFence")(impl->device,&create,nullptr,&state.images[n].own_fence));}
            const bool sampled_compute=(state.source.usage&VK_IMAGE_USAGE_SAMPLED_BIT)&&(impl->families[family]&VK_QUEUE_COMPUTE_BIT);
            state.gpu=std::make_unique<ModMenuGpu>(impl->instance,impl->physical,impl->device,impl->gipa,impl->gdpa,impl->loader,queue,family,state.source.format,state.source.extent,state.source.images,impl->layout,input.dpi,sampled_compute,impl->present_fences);
        }
        if(!retry){auto readiness=state.gpu->readiness();
            // The panel's next render slot is still in use by an earlier frame:
            // the same bounded wait, from the same budget.
            if(readiness==ModMenuGpuReadiness::Busy&&state.wait.budget()){
                const auto started=std::chrono::steady_clock::now();readiness=state.gpu->readiness(state.wait.budget());
                if(readiness!=ModMenuGpuReadiness::Failed)impl->settle(state,false,readiness==ModMenuGpuReadiness::Ready,elapsed_ns(started));}
            if(readiness==ModMenuGpuReadiness::Busy){++state.counts.skipped_slot;return;}
            if(readiness==ModMenuGpuReadiness::Failed){impl->close(state,5,"mod-menu.close.renderer-failed");return;}}
        if(owned&&impl->present_fences){fence=image.own_fence;const auto result=impl->fn<PFN_vkResetFences>("vkResetFences")(impl->device,1,&fence);if(retry&&result!=VK_SUCCESS)output.stop=result;check(result);}
        if(!retry){
            if(!have_input)input=mod_input_drain(state.window);
            if(!input.open)return;
            auto settings=mod_settings_snapshot();bool close=false;
            const auto result=state.gpu->draw(index,output.present.waitSemaphoreCount,output.present.pWaitSemaphores,settings,status,impl->expanded,close,input,&impl->placement);
            if(result.changed)request_mod_settings(settings);
            if(close)impl->close(state,6,"mod-menu.close.menu-request");
            if(result.avatar_action.kind!=AvatarActionKind::None
#ifdef EVRM_DEV_HELPER
                &&!(input.virtual_menu&&result.avatar_action.kind==AvatarActionKind::Browse)
#endif
            )apply_avatar_action(result.avatar_action,reinterpret_cast<std::uintptr_t>(state.window));
            if(result.report_action.kind!=DebugReportActionKind::None
#ifdef EVRM_DEV_HELPER
                &&!(input.virtual_menu&&result.report_action.kind==DebugReportActionKind::OpenFolder)
#endif
            )debug_report_apply(result.report_action);
            if(result.result==VK_NOT_READY&&!result.submitted){++state.counts.skipped_other;return;}
            const auto action=image.ownership.submit_result(result.result);
            if(action==ModPresentAction::Stop){output.stop=result.result;impl->uncertain=true;impl->close(state,7,"mod-menu.close.submit-failed");return;}
            if(!result.submitted){impl->close(state,8,"mod-menu.close.submit-unavailable");return;}
            // Counted as drawn where the other route counts it: once submitted.
            if(!impl->present_fences){++state.counts.drawn;image.draw_fence=result.fence;impl->finish_draw(state,image,output);return;}
        }
        // No allocation or other fallible operation follows successful submit.
        if(!retry)++state.counts.drawn;
        image.present_fence=fence;image.borrowed=!owned;output.wait=state.gpu->completion(index);output.present_fence=fence;output.inserted=true;output.consumed=true;
        if(!owned)impl->fence_watch.store(true,std::memory_order_release);
        if(owned){output.private_fence=true;output.fence_info=info<VkSwapchainPresentFenceInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR);output.fence_info.swapchainCount=1;
            output.fence_info.pNext=chain.fence?chain.fence->pNext:original.pNext;}
        output.stop=VK_SUCCESS;
        }catch(...){for(auto& item:impl->swaps){item.second->disabled=true;impl->close(*item.second,9,"mod-menu.close.presentation-exception");}log_event("mod-menu.presentation-unavailable");}
    }catch(...){output.stop=VK_ERROR_OUT_OF_HOST_MEMORY;}
}
void ModOverlay::presented(const ModOverlayPresentation& presentation,VkResult result)noexcept {
    try{std::lock_guard<std::mutex> guard(impl->mutex);const auto& info=presentation.present;
        if(info.swapchainCount!=1||!info.pSwapchains||!info.pImageIndices)return;
        const auto found=impl->swaps.find(info.pSwapchains[0]);if(found==impl->swaps.end())return;
        auto& state=*found->second;const auto index=info.pImageIndices[0];if(index>=state.source.images.size())return;
        auto& image=state.images[index];
        if(state.gpu&&(result==VK_ERROR_DEVICE_LOST||result==VK_ERROR_OUT_OF_DATE_KHR||result==VK_ERROR_SURFACE_LOST_KHR))state.gpu->report_invalidated();
        if(presentation.inserted){image.ownership.present_result(result);image.prefix_retry=false;if(state.gpu)state.gpu->report_presented(index,result);}
        else{image.ownership.original_presented();image.prefix_retry=presentation.consumed&&(result==VK_ERROR_OUT_OF_HOST_MEMORY||result==VK_ERROR_OUT_OF_DEVICE_MEMORY);
            // A finished menu frame reports its Present like an inserted one. The
            // frame stays reportable until a Present of it is actually enqueued.
            if(presentation.drawn&&state.gpu)state.gpu->report_presented(index,result);
            if(!image.prefix_retry)image.drawn=false;}
        if(result<0)impl->close(state,10,"mod-menu.close.present-failed");
    }catch(...){}
}
void ModOverlay::fence_changing(VkFence fence,bool destroying)noexcept {
    if(!impl->fence_watch.load(std::memory_order_acquire))return;
    try{std::lock_guard<std::mutex> guard(impl->mutex);for(auto& item:impl->swaps)for(auto& image:item.second->images)
        if(image.borrowed&&image.present_fence==fence&&image.ownership.waiting_present()){
            impl->refresh(image);if(destroying&&image.ownership.waiting_present()){image.ownership.uncertain();image.present_fence=VK_NULL_HANDLE;impl->uncertain=true;impl->close(*item.second,11,"mod-menu.close.borrowed-fence");}}
    }catch(...){}
}
bool ModOverlay::menu_open()const noexcept{return impl&&impl->reporting_menu_open.load(std::memory_order_relaxed);}
}
