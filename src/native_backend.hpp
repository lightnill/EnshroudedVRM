#pragma once
#include "mtoon_menu_status.hpp"
#include "native_state.hpp"
#include "native_publication.hpp"
#include "avatar_service.hpp"
#include "native_player_pose_owner.hpp"
#include "native_avatar_assets.hpp"
#include <vulkan/vk_layer.h>
#include <array>
#include <filesystem>
#include <mutex>
#ifdef EVRM_NATIVE_BACKEND_TESTING
#include "native_owner.hpp"
#include "native_menu_owner.hpp"
#endif

namespace evrm {
class NativeClipPipelines;
class NativeBufferMemory;
class NativeImageMemory;
struct DeviceFeaturesObservation;
struct NativePoseOwner;
struct DevFallbackFact;
#ifdef EVRM_NATIVE_BACKEND_TESTING
// CPU fixture only. Normal production builds have no owner override API.
struct NativeBackendTestOwner {
    virtual ~NativeBackendTestOwner()=default;
    virtual bool capture(NativeOwnerCandidate&,std::string&,NativeOwnerObservationStats* stats=nullptr) const noexcept=0;
    virtual bool revalidate(NativeOwnerCandidate&,std::string&,NativeOwnerObservationStats* stats=nullptr) const noexcept=0;
    virtual bool capture_players(const std::vector<NativePlayerIdentity>& ids,std::vector<NativeOwnerCandidate>& out,std::string& why,const NativeOwnerLimits&,NativeOwnerObservationStats* stats=nullptr)const noexcept {
        out.clear();if(ids.size()!=1||!ids[0].local)return false;NativeOwnerCandidate c;if(!capture(c,why,stats))return false;out.push_back(std::move(c));return true;
    }
    virtual NativePlayerOwnerBatch capture_available_players(const std::vector<NativePlayerIdentity>& ids,std::string& why,const NativeOwnerLimits& limits,NativeOwnerObservationStats* stats=nullptr)const noexcept {
        try{std::vector<NativeOwnerCandidate> owners;
            if(ids.empty()||ids.size()>16||!capture_players(ids,owners,why,limits,stats)||owners.size()!=ids.size()||owners.front().guards.empty())return {};
            NativePlayerOwnerBatch batch;batch.proof=owners.front().guards;
            for(std::size_t i=0;i<ids.size();++i){const auto& c=owners[i];
                if(c.account!=ids[i].account||c.entity_id!=ids[i].entity_id||c.connection!=ids[i].connection||c.models.empty()||&c.guards.view()!=&batch.proof.view())return {};
                batch.players.push_back({ids[i],NativePlayerOwnerStatus::Ready,std::move(owners[i])});
            }
            batch.valid=true;return batch;
        }catch(...){return {};}
    }
    virtual NativePlayerOwnerBatch capture_independent_players(const std::vector<NativePlayerIdentity>& ids,std::string& why,const NativeOwnerLimits& limits,NativeOwnerObservationStats* stats=nullptr)const noexcept {
        return capture_available_players(ids,why,limits,stats);
    }
    virtual bool revalidate_players(std::vector<NativeOwnerCandidate>& out,std::string& why,const NativeOwnerLimits&,NativeOwnerObservationStats* stats=nullptr)const noexcept {
        return out.size()==1&&revalidate(out[0],why,stats);
    }
    virtual bool capture_menu(NativeMenuOwnerCandidate& out,std::string& why)const noexcept{out={};why.clear();return false;}
    virtual bool revalidate_menu(NativeMenuOwnerCandidate& out,std::string& why)const noexcept{out={};why.clear();return false;}
};
#endif
// Private storage kept for reuse, for diagnostics. created and reissued are
// cumulative since the device was created; idle and idle_bytes are one pool's
// state at one instant. A pool that was never requested is available and
// empty. The buffer pool counts no creations: its created and reissued stay 0.
struct NativePrivateReusePool {bool available=false;std::uint64_t created=0,reissued=0,idle=0,idle_bytes=0;};
struct NativePrivateReuseSample {bool enabled=false;NativePrivateReusePool volume,probe,buffer;};
// Explicit native-pass experiments. Replacement additionally requires current
// CPU ownership, matched per-primary coverage and the shared GPU commit.
class NativeBackend {
public:
    NativeBackend(VkInstance,VkPhysicalDevice,VkDevice,PFN_vkGetInstanceProcAddr,PFN_vkGetDeviceProcAddr,PFN_vkSetDeviceLoaderData,const std::filesystem::path&,bool independent_blend_enabled=false,bool replacement=false,bool partially_bound_enabled=false,bool mesh_enabled=false,const DeviceFeaturesObservation* original_features=nullptr,std::uint32_t request_api_version=0);
    ~NativeBackend();
    NativeState& state() noexcept;
    NativeClipPipelines* clipping() noexcept;
    NativeBufferMemory* buffer_memory() noexcept;
    NativeImageMemory* image_memory() noexcept;
    bool mouth_gpu_unavailable()const noexcept;
    // Diagnostics only: read-only and never waits. False when the backend itself was busy: nothing in `out` is valid.
    // True otherwise; a pool whose own lock was busy has available=false and zero counts, the others are filled.
    bool private_reuse_sample(NativePrivateReuseSample& out)const noexcept;
    MToonMenuStatus mtoon_menu_status(const std::shared_ptr<const AvatarAppearance>&,const std::string& subject)const noexcept;
    std::shared_ptr<const NativePoseOwner> pose_owner(std::uint64_t source_epoch)noexcept;
    std::vector<NativePlayerPoseOwner> player_pose_owners(std::uint64_t,const std::vector<AvatarSubjectSelection>&) noexcept;
    NativeAvatarUploadState prepare_player_model(VkQueue,std::uint32_t,const AvatarCandidatePtr&) noexcept;
    bool player_model_ready(const AvatarCandidate&)const noexcept;
    bool activate_player_model(const AvatarCandidate&,bool(*)(void*,std::uint64_t)noexcept,void*) noexcept;
    void retain_player_models(const std::vector<AvatarSubjectSelection>&) noexcept;
    // Host construction shares this mutex with guarded buffer/image backing,
    // descriptor mutation and resource/layout/set/pool/pipeline teardown.
    // This creates no GPU dependency or lease beyond the caller's lock scope.
    // try_only is for nonblocking coordination; the ordinary hook waits.
    std::unique_lock<std::mutex> native_source_guard(bool try_only=false);
#ifdef EVRM_NATIVE_BACKEND_TESTING
    void test_owner(std::shared_ptr<const NativeBackendTestOwner>) noexcept;
#endif
    void publish(VkQueue,std::uint32_t family,std::shared_ptr<const NativeAvatarPublication>,std::uint64_t source_buffer_epoch=0)noexcept;
    NativeAvatarUploadState prepare_model(VkQueue,std::uint32_t,const AvatarCandidatePtr&)noexcept;
    bool activate_model(const AvatarCandidate&,bool(*)(void*,std::uint64_t)noexcept,void*)noexcept;
    void set_replacement_enabled(bool)noexcept;
    void pipeline_layout_created(VkPipelineLayout,const VkPipelineLayoutCreateInfo&)noexcept;
    void pipeline_layout_destroyed(VkPipelineLayout)noexcept;
    void command_begin(VkCommandBuffer,const VkCommandBufferBeginInfo&)noexcept;
#if defined(EVRM_DEV_HELPER)||defined(EVRM_NATIVE_BACKEND_TESTING)
    // Diagnostics only: what the forced two-player test judged in each phase, and the mix of the last owner read.
    // Copies existing results; reads no game memory. Returns false without waiting when the backend is busy.
    bool player_fallback_facts(DevFallbackFact&,std::uint64_t now_ms)const noexcept;
#endif
    void allocated(const VkCommandBufferAllocateInfo&,const VkCommandBuffer*)noexcept;
    void command_reset(VkCommandBuffer)noexcept;
    void pool_reset(VkCommandPool)noexcept;
    void pool_destroyed(VkCommandPool)noexcept;
    void command_freed(std::uint32_t,const VkCommandBuffer*)noexcept;
    void incoming_rendering(VkCommandBuffer,const VkRenderingInfo&)noexcept;
    void rendering_unavailable(VkCommandBuffer)noexcept;
    void before_rendering(VkCommandBuffer,const VkRenderingInfo&,const char* release_trigger=nullptr)noexcept;
    void before_end_rendering(VkCommandBuffer)noexcept;
    void end_rendering(VkCommandBuffer)noexcept;
    bool pose_capture_boundary(VkCommandBuffer)noexcept;
    void render_current(VkCommandBuffer)noexcept;
    void draw(VkCommandBuffer,VkBuffer,VkDeviceSize,VkBuffer,VkDeviceSize,std::uint32_t,std::uint32_t)noexcept;
    void dispatch(VkCommandBuffer,bool capture_owner=true,std::uint32_t x=0,std::uint32_t y=0,std::uint32_t z=0,std::uint32_t observed_family=UINT32_MAX)noexcept;
    void barriers(VkCommandBuffer,VkPipelineStageFlags,VkPipelineStageFlags,VkDependencyFlags,
                  std::uint32_t,const VkMemoryBarrier*,std::uint32_t,const VkBufferMemoryBarrier*,
                  std::uint32_t,const VkImageMemoryBarrier*)noexcept;
    void barriers2(VkCommandBuffer,const VkDependencyInfo*)noexcept;
    void unsupported_draw(VkCommandBuffer)noexcept;
    void uncovered_draw(VkCommandBuffer,const char* command_name=nullptr)noexcept;
    void before_native_draw(VkCommandBuffer)noexcept;
    void after_native_draw(VkCommandBuffer)noexcept;
    void before_attachment_clear(VkCommandBuffer)noexcept;
    void scope_unsupported(VkCommandBuffer,const char* reason=nullptr)noexcept;
    // VK_SUCCESS forwards the original call. After an uncertain native submit
    // failure, a retry of its private CB retains that original error until the
    // original queue is proven complete; no potentially pending slot is edited.
    VkResult before_submit(VkQueue,std::uint32_t,const VkSubmitInfo*)noexcept;
    VkResult before_submit2(VkQueue,std::uint32_t,const VkSubmitInfo2*)noexcept;
    void submission_result(VkQueue,VkResult)noexcept;
    void command_end(VkCommandBuffer,VkResult)noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
