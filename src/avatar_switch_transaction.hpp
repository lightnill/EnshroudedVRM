#pragma once
#include "avatar_model.hpp"
#include "native_publication.hpp"
namespace evrm {
inline bool avatar_switch_pose_matches(const std::shared_ptr<const NativeAvatarPublication>& root,
    const PreparedAvatar& model,std::uint64_t epoch,std::uint64_t now,const char** failure=nullptr)noexcept {
    const auto reject=[&](const char* reason){if(failure)*failure=reason;return false;};
    const auto matches=[&](const NativeAvatarPublication& view){
        if(!model.asset)return reject("model-asset-missing");
        if(!model.skin)return reject("model-skin-missing");
        if(view.asset!=model.asset)return reject("pose-asset-mismatch");
        if(!view.skinning)return reject("pose-skinning-missing");
        if(view.skinning->asset!=model.skin)return reject("pose-skin-mismatch");
        if(view.geometry!=model.skin->layout)return reject("pose-geometry-mismatch");
        if(!view.serial)return reject("pose-serial-missing");
        if(!epoch)return reject("source-epoch-missing");
        if(view.source_buffer_epoch!=epoch)return reject("pose-epoch-mismatch");
        if(!view.source_instances)return reject("pose-instances-missing");
        if(!native_pose_is_fresh(view.published_milliseconds,now))return reject("pose-expired");
        return true;
    };
    if(!root)return reject("pose-publication-missing");
    if(root->additional_views.size()>3)return reject("pose-view-budget");
    if(!matches(*root))return false;
    for(const auto& child:root->additional_views){
        if(!child)return reject("pose-child-missing");
        if(!child->additional_views.empty())return reject("pose-child-nested");
        if(!matches(*child))return false;
        if(native_publication_view(root,child->source_instances)!=child)return reject("pose-child-source-ambiguous");
    }
    if(native_publication_view(root,root->source_instances)!=root)return reject("pose-root-source-ambiguous");
    return true;
}
inline bool avatar_switch_player_pose_matches(const std::shared_ptr<const NativeAvatarPublication>& root,
    const std::string& subject,std::uint64_t generation,const PreparedAvatar& model,std::uint64_t epoch,std::uint64_t now,const char** failure=nullptr)noexcept {
    const auto reject=[&](const char* reason){if(failure)*failure=reason;return false;};
    if(!root)return reject("pose-publication-missing");
    if(root->subject!=subject)return reject("pose-subject-mismatch");
    if(root->assignment_generation!=generation)return reject("pose-generation-mismatch");
    if(!avatar_switch_pose_matches(root,model,epoch,now,failure))return false;
    for(const auto& child:root->additional_views){
        if(child->subject!=subject)return reject("pose-child-subject-mismatch");
        if(child->assignment_generation!=generation)return reject("pose-child-generation-mismatch");
    }
    return true;
}

}
