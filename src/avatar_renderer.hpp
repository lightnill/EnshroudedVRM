#pragma once
#include <vulkan/vulkan.h>
#include <memory>
#include <optional>
#include "native_publication.hpp"
#include "native_player_pose_owner.hpp"
#include "mod_menu_status.hpp"
#include "avatar_service.hpp"

namespace evrm {
namespace remote_voice {class RenderFrame;}
class GpuProbe;
class GraphicsState;
struct NativePoseOwner;
class AvatarRenderer {
public:
    explicit AvatarRenderer(VkDevice);
    ~AvatarRenderer();
    bool enabled() const;
    ModMouthSupport mouth_support()const noexcept;
    std::shared_ptr<const NativeAvatarPublication> native_publication() const noexcept;
    std::shared_ptr<const PreparedAvatar> prepared_model()const noexcept;
    bool stage_candidate(const AvatarCandidatePtr&,bool gpu_ready,std::string& error)noexcept;
    bool commit_candidate(const AvatarCandidate&,std::uint64_t source_epoch)noexcept;
    // If the original presentation semaphores have been consumed by our GPU
    // submission, the caller must present with zero waits, including on failure.
    bool before_present(VkQueue, const VkPresentInfoKHR&, GpuProbe&, GraphicsState&,
                        bool& consumed_waits,uint64_t source_buffer_epoch=0,
                        std::shared_ptr<const NativePoseOwner> pose_owner={}) noexcept;
    std::shared_ptr<const PreparedAvatar> prepared_player_model(const std::string& subject)const noexcept;
    bool stage_player_candidate(const AvatarCandidatePtr&,bool gpu_ready,std::string& error)noexcept;
    bool commit_player_candidate(const AvatarCandidate&,std::uint64_t source_epoch)noexcept;
    void retain_player_models(const std::vector<AvatarSubjectSelection>&)noexcept;
    std::optional<remote_voice::RenderFrame> remote_mouths(const std::vector<AvatarSubjectSelection>*)noexcept;
    bool before_present_players(VkQueue,const VkPresentInfoKHR&,GpuProbe&,GraphicsState&,
        bool& consumed_waits,std::uint64_t source_buffer_epoch,const std::vector<NativePlayerPoseOwner>&,const remote_voice::RenderFrame* remote=nullptr)noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
