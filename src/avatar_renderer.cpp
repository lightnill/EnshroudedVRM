#include "avatar_load_diagnostics.hpp"
#define VK_NO_PROTOTYPES
#include "runtime_log.hpp"
#include "debug_report_sources.hpp"
#ifdef EVRM_DEV_HELPER
#include "dev_helper_input.hpp"
#include "dev_pose_shadow.hpp"
#include <fstream>
#endif
#include "avatar_renderer.hpp"
#include "graphics_state.hpp"
#include "gpu_probe.hpp"
#include "enshrouded_bridge.hpp"
#include "retarget.hpp"
#include "spring_bones.hpp"
#include "spring_frame.hpp"
#include "native_instance_qualifiers.hpp"
#include "native_pose_owner.hpp"
#include "native_tool_slots.hpp"
#include "voice_inputs.hpp"
#include "mouth_publication.hpp"
#include "remote_voice_render.hpp"
#include "mod_settings_service.hpp"
#include "fallback_diagnostics.hpp"
#include "avatar_runtime.hpp"
#include "standalone_startup.hpp"
#include "avatar_switch_transaction.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <set>
#include <mutex>
#include <chrono>

namespace evrm {
namespace {
std::wstring env(const wchar_t* name) {
    const auto count=GetEnvironmentVariableW(name,nullptr,0);if(!count||count>32768)return{};
    std::wstring value(count,L'\0');const auto n=GetEnvironmentVariableW(name,value.data(),count);
    if(!n||n>=count)return{};
    value.resize(n);
    return value;
}
vrm::Matrix product(const vrm::Matrix& a,const vrm::Matrix& b) {
    vrm::Matrix out{};for(int c=0;c<4;++c)for(int r=0;r<4;++r)for(int k=0;k<4;++k)out[c*4+r]+=a[k*4+r]*b[c*4+k];return out;
}

}
class DevPoseWorker;
struct AvatarCpuModel {
    std::shared_ptr<const PreparedAvatar> prepared;
    const vrm::Avatar& avatar;
    std::unique_ptr<vrm::SpringBones> springs;
    std::unique_ptr<SecondaryHandContact> secondary_contact;
    struct ViewMotion {
        std::unique_ptr<vrm::SpringBones> springs;
        std::unique_ptr<vrm::Retargeter> retargeter;
        SecondaryContactActivation contact;
        std::array<std::uint32_t,3> origin{};
        bool origin_known=false;
    };
    std::map<std::uint64_t,ViewMotion> view_motion;
    struct MotionBinding {
        std::shared_ptr<const NativePoseOwner> owner;
        NativePreviewStamp preview;
        std::uint64_t epoch=0;
    };
    std::map<std::uint64_t,MotionBinding> motion_bindings;
    void bind_motion(std::uint64_t source,const std::shared_ptr<const NativePoseOwner>& owner,
        std::uint64_t epoch,const NativePreviewStamp& preview){
        const auto found=motion_bindings.find(source);
        if(found!=motion_bindings.end()){
            const auto& old=found->second;
            const bool same=old.epoch==epoch&&bool(old.owner)==bool(owner)&&
                (owner?(same_native_owner_selection(old.owner->candidate,owner->candidate)&&same_native_pose_allocation(old.owner->source,owner->source)):
                    (old.preview.subject==preview.subject&&old.preview.source.epoch==preview.source.epoch&&old.preview.source.same(preview.source)));
            // Request serials authorize each preview sample; the same actor and
            // allocation keep their history across fresh requests.
            if(!same)view_motion.erase(source);
        }else if(motion_bindings.size()>=4){motion_bindings.clear();view_motion.clear();}
        motion_bindings[source]={owner,preview,epoch};
    }
    ViewMotion& motion(std::uint64_t source){
        if(!view_motion.count(source)&&view_motion.size()>=4)view_motion.clear();
        return view_motion[source];
    }
    vrm::RetargetResult retarget_pose(const vrm::SourcePose& source,const vrm::RetargetOptions& options,std::uint64_t view=0){
        const auto found=view_motion.find(view);
        if(found!=view_motion.end()&&found->second.retargeter)return found->second.retargeter->update(source,options);
        // Rejected sources must not evict accepted spring/contact histories.
        auto prepared=std::make_unique<vrm::Retargeter>(avatar);
        auto result=prepared->update(source,options);
        if(result)motion(view).retargeter=std::move(prepared);
        return result;
    }
    double contact_ms=0,contact_residual=0;
    unsigned contact_samples=0,contact_two_hand=0,contact_bow=0,contact_clamped=0;
    double spring_ms=0,spring_max_offset=0;
    unsigned spring_samples=0,spring_steps=0,spring_resets=0;
    const char* spring_error=nullptr;
    unsigned pose_ambiguity_diagnostics=0;
    std::array<std::uint64_t,8> pose_ambiguity_keys{};
    std::shared_ptr<const vrm::Avatar> native_asset;
    std::shared_ptr<const NativeSkinAsset> native_skin_asset;
    explicit AvatarCpuModel(std::shared_ptr<const PreparedAvatar> value):
        prepared(std::move(value)),avatar(*prepared->asset),
        native_asset(prepared->asset),native_skin_asset(prepared->skin){
        if(env(L"ENSHROUDED_VRM_SPRING_BONES")!=L"0"&&!avatar.spring_joints.empty())
            springs=vrm::make_optional_springs(avatar,vrm::SpringMotion::Inertial);
        if(springs&&!springs->ready())springs.reset();
        secondary_contact=std::make_unique<SecondaryHandContact>(avatar);
    }
    void apply_secondary_contact(vrm::RetargetResult&pose,const vrm::SourcePose&source,NativeAvatarPublication&candidate) noexcept {
        if(!secondary_contact||!secondary_contact->ready())return;
        const auto started=std::chrono::steady_clock::now();
        try {
            auto& secondary_activation=motion(candidate.source_instances).contact;
            std::uint64_t owner=0,observed=0;
            const auto now=GetTickCount64();
            const auto raw=read_native_hand_contact_mode(candidate,now,owner,&observed);
            const auto mode=secondary_activation.observe(raw,candidate.published_milliseconds,observed,owner,candidate.source_buffer_epoch);
            if(mode!=SecondaryHandContactMode::None) {
                auto revised=pose;
                const auto result=secondary_contact->update(source,candidate.tool_hands,candidate.height_scale,candidate.forward_sign,mode,revised);
                if(result.applied) {
                    const auto hands=make_tool_hand_corrections(avatar,source,revised,candidate.height_scale,candidate.forward_sign);
                    std::uint64_t owner_after=0;
                    if(hands[0].valid&&hands[1].valid&&read_native_hand_contact_mode(candidate,GetTickCount64(),owner_after)==mode&&owner_after==owner) {
                        auto baseline=std::make_shared<NativeSecondaryContactBaseline>();
                        baseline->pose=std::move(pose);baseline->hands=candidate.tool_hands;
                        pose=std::move(revised);candidate.tool_hands=hands;
                        candidate.secondary_baseline=std::move(baseline);candidate.secondary_mode=mode;candidate.secondary_owner=owner;
                        if(mode==SecondaryHandContactMode::TwoHanded)++contact_two_hand;else ++contact_bow;
                        if(result.clamped)++contact_clamped;
                        contact_residual=std::max(contact_residual,result.residual);
                    } else secondary_activation={};
                }
            }
        }catch(...){view_motion.clear();} // Optional contact cannot suppress a valid avatar.
        contact_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
        if(++contact_samples==300) {
            log_event_lazy([&]{return "avatar.secondary-contact samples=300 two-hand="+std::to_string(contact_two_hand)+" bow="+std::to_string(contact_bow)+" clamped="+std::to_string(contact_clamped)+" max-residual="+std::to_string(contact_residual)+" ms-per-pose="+std::to_string(contact_ms/contact_samples);});
            contact_samples=contact_two_hand=contact_bow=contact_clamped=0;contact_ms=contact_residual=0;
        }
    }
    vrm::SpringFrame spring_frame(const PlayerFrame& frame,std::uint64_t captured_ms,std::uint64_t epoch,float height_scale,const ViewMotion* state)const{
        vrm::SpringFrame input;input.timestamp_ms=captured_ms;input.source_epoch=epoch;
        input.actor_id=frame.parts.front().instance_id;
        const auto basis=native_avatar_basis(avatar.version);
        input.gravity_to_world=basis;
        input.model_to_world=product(frame.actor_world,basis);
        for(int c=0;c<3;++c)for(int r=0;r<3;++r)input.model_to_world[c*4+r]*=height_scale;
        if(state&&state->origin_known)input.origin_delta=spring_origin_delta(frame.camera_packed_origin,state->origin);
        return input;
    }
    void apply_springs(vrm::RetargetResult& pose,const PlayerFrame& frame,std::uint64_t captured_ms,std::uint64_t epoch,float height_scale,std::uint64_t source=0) {
        if(!springs||!springs->joint_count())return;
        auto& state=motion(source);
        if(!state.springs)state.springs=vrm::make_optional_springs(avatar,vrm::SpringMotion::Inertial);
        if(!state.springs||!state.springs->ready())return;
        auto& springs=state.springs;
        const auto input=spring_frame(frame,captured_ms,epoch,height_scale,&state);
        state.origin=frame.camera_packed_origin;state.origin_known=true;
        const auto begin=std::chrono::steady_clock::now();
        const auto update=springs->update(pose,input);
        spring_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
        spring_steps+=update.steps;spring_resets+=update.reset?1u:0u;spring_max_offset=std::max(spring_max_offset,update.max_offset);
        if(update.error){if(spring_error!=update.error){spring_error=update.error;log_event_lazy([&]{return std::string("avatar.spring-unavailable ")+spring_error;});}}
        else spring_error=nullptr;
        if(++spring_samples==300) {
            log_event_lazy([&]{return "avatar.spring-timing-ms mean="+std::to_string(spring_ms/spring_samples)+" joints="+std::to_string(springs->joint_count())+" steps="+std::to_string(spring_steps)+" resets="+std::to_string(spring_resets)+" max-offset="+std::to_string(spring_max_offset);});
            spring_samples=spring_steps=spring_resets=0;spring_ms=spring_max_offset=0;
        }
    }
    std::shared_ptr<NativeAvatarPublication> build_native_view(DevPoseWorker* observer,const GpuSnapshot& snapshot,std::uint64_t serial,std::uint64_t presentation,
        EnshroudedBridge& bridge,const MouthSnapshot& current_mouth,float mouth_strength,float debug_offset,
        std::array<double,5>& timings,bool report_ambiguity=false,bool* source_valid=nullptr,
        const std::shared_ptr<const NativePoseOwner>& pose_owner={},std::string* failure_detail=nullptr,
        const std::string& subject={},NativePlayerIdentity identity={},std::uint64_t assignment_generation=0,
        const std::shared_ptr<const AvatarAppearance>& appearance={},
        const remote_voice::RenderFrame* remote=nullptr) {
        if(source_valid)*source_valid=false;
        if(failure_detail)failure_detail->clear();
        const auto started=std::chrono::steady_clock::now();
        const auto instances_source=snapshot.buffers.find("instances");
        const auto selection=pose_owner&&instances_source!=snapshot.buffers.end()&&
            instances_source->second.binding.buffer==pose_owner->source.info.buffer?pose_owner:nullptr;
        // A remote subject is world-only. A missing/currently different owner
        // must never fall through to the accepted local menu-pose fallback.
        if(!subject.empty()&&(!selection||snapshot.preview_subject.source.epoch||
            selection->candidate.account!=identity.account||selection->candidate.entity_id!=identity.entity_id||
            selection->candidate.connection!=identity.connection||identity.local||!identity.account))
            throw std::runtime_error("Remote world owner unavailable");
        const auto frame=bridge.read_player_frame(snapshot,selection.get());if(!frame){
            if(failure_detail)try{*failure_detail=frame.diagnostic;}catch(...){}
            if(report_ambiguity&&pose_ambiguity_diagnostics<8&&!frame.diagnostic.empty()&&frame.error!="No catalog-compatible player parts in capture"){
                // Diagnostic-only deduplication: repeated loading rejects must
                // not consume all eight samples before gameplay begins.
                std::uint64_t key=14695981039346656037ull;
                const auto add_text=[&](const std::string& value){for(unsigned char c:value)key=(key^c)*1099511628211ull;key=(key^255u)*1099511628211ull;};
                add_text(frame.error);add_text(frame.diagnostic);key=(key^snapshot.source_epoch)*1099511628211ull;
                const auto end=pose_ambiguity_keys.begin()+pose_ambiguity_diagnostics;
                if(std::find(pose_ambiguity_keys.begin(),end,key)==end){
                    pose_ambiguity_keys[pose_ambiguity_diagnostics++]=key;
                    log_event_lazy([&]{return "avatar.pose-ambiguity sample="+std::to_string(pose_ambiguity_diagnostics)+
                        " presentation="+std::to_string(presentation)+" sequence="+std::to_string(snapshot.sequence)+
                        " epoch="+std::to_string(snapshot.source_epoch)+" captured-ms="+std::to_string(snapshot.captured_milliseconds)+
                        " source="+std::to_string(reinterpret_cast<std::uintptr_t>(snapshot.buffers.at("instances").binding.buffer))+
                        " reason="+frame.error+" detail={"+frame.diagnostic+"}";});
                }
            }
            throw std::runtime_error(frame.error);
        }
        if(subject.empty()&&debug_report_sources_pending())debug_report_observe_player(frame,snapshot.captured_milliseconds);
#ifdef EVRM_DEV_HELPER
        dev_helper_observe_player(frame,snapshot.captured_milliseconds,snapshot.source_epoch,selection.get(),&snapshot.preview_subject,
            snapshot.buffers.count("instances")?std::uint64_t(reinterpret_cast<std::uintptr_t>(snapshot.buffers.at("instances").binding.buffer)):0,&snapshot.dev_origin,subject.empty()?0:identity.entity_id,&snapshot);
#endif
        const auto identified=std::chrono::steady_clock::now();
        vrm::RetargetOptions options;options.align_rest_directions=true;
        options.source_to_avatar_basis=native_avatar_basis(avatar.version);
        options.source_rest_height=frame.source_pose.rest.at("head")[13];options.avatar_rest_height=avatar.nodes[avatar.humanoid.at("head")].world[13];
        if(!std::isfinite(options.source_rest_height)||options.source_rest_height<=0)throw std::runtime_error("Source rest height unavailable");
        const auto source=snapshot.buffers.at("instances").binding.buffer;
        if(!source)throw std::runtime_error("Native instance source unavailable");
        if(source_valid)*source_valid=true;
        bind_motion(reinterpret_cast<std::uintptr_t>(source),selection,snapshot.source_epoch,snapshot.preview_subject);
#ifdef EVRM_DEV_HELPER
        DevReplayScope replay;
        if(observer&&native_skin_asset&&selection&&!snapshot.preview_subject.source.epoch){
            const auto begin=shadow_time();
            ++observer->totals->offered;
            try{
                auto job=std::make_shared<DevPoseReplay>();
                job->avatar=native_asset;job->skin=native_skin_asset;job->source=frame.source_pose;job->options=options;
                job->scale=options.source_rest_height/options.avatar_rest_height;job->forward=native_avatar_forward_sign(avatar.version);
                auto state=view_motion.find(reinterpret_cast<std::uintptr_t>(source));
                if(springs&&springs->joint_count()){
                    const auto* motion_state=state==view_motion.end()?nullptr:&state->second;
                    job->use_springs=true;job->spring_input=spring_frame(frame,snapshot.captured_milliseconds,snapshot.source_epoch,job->scale,motion_state);
                    if(motion_state&&motion_state->springs)job->springs=motion_state->springs->observation_copy();
                }
                job->stamp=std::make_shared<DevPoseStamp>();job->stamp->serial=serial;job->stamp->presentation=presentation;
                job->stamp->totals=observer->totals;job->stamp->queued=shadow_time();
                if(observer->offer(job))replay.job=std::move(job);
            }catch(...){++observer->totals->errors;}
            observer->totals->launch_ns+=shadow_time()-begin;
        }
#else
        (void)observer;
#endif
        auto pose=retarget_pose(frame.source_pose,options,reinterpret_cast<std::uintptr_t>(source));if(!pose)throw std::runtime_error("Retarget: "+pose.error);
        apply_springs(pose,frame,snapshot.captured_milliseconds,snapshot.source_epoch,options.source_rest_height/options.avatar_rest_height,reinterpret_cast<std::uintptr_t>(source));
        const auto posed=std::chrono::steady_clock::now();
        auto publication=std::make_shared<NativeAvatarPublication>();publication->asset=native_asset;publication->pose_owner=selection;
        publication->subject=subject;publication->player_identity=identity;publication->assignment_generation=assignment_generation;
        publication->appearance=appearance;
        if(!publication->appearance&&subject.empty())if(const auto menu=avatar_runtime_snapshot();menu&&menu->fingerprint==prepared->fingerprint)publication->appearance=menu->appearance;
        publication->serial=serial;publication->presentation_serial=presentation;publication->published_milliseconds=snapshot.captured_milliseconds;
        publication->source_buffer_epoch=snapshot.source_epoch;
        publication->preview_subject=snapshot.preview_subject;
        publication->height_scale=options.source_rest_height/options.avatar_rest_height;
        publication->forward_sign=native_avatar_forward_sign(avatar.version);publication->diagnostic_x=debug_offset;
        publication->tool_hands=make_tool_hand_corrections(avatar,frame.source_pose,pose,publication->height_scale,publication->forward_sign);
        if(source_valid)*source_valid=false;
        const auto instances=snapshot.buffers.find("instances");if(instances==snapshot.buffers.end())throw std::runtime_error("Native instance metadata unavailable");
        for(const auto& part:frame.parts) {
            const auto offset=std::size_t(part.instance_id)*128+112;
            if(offset>instances->second.bytes.size()||4>instances->second.bytes.size()-offset)throw std::runtime_error("Native instance tag unavailable");
            std::uint32_t tag=0;std::memcpy(&tag,instances->second.bytes.data()+offset,4);
            publication->parts.push_back({part.instance_id,part.model_index,part.skin_matrix_offset,tag});
        }
        std::string reason;
        if(!collect_native_instance_qualifiers(instances->second.bytes.data(),instances->second.bytes.size(),
            publication->parts,publication->instance_qualifiers,reason)) throw std::runtime_error("Native qualifiers: "+reason);
        publication->source_instances=reinterpret_cast<std::uintptr_t>(instances->second.binding.buffer);
        publication->source_instance_offset=instances->second.binding.offset;publication->source_instance_range=instances->second.binding.range;
        if(source_valid)*source_valid=true;
        apply_secondary_contact(pose,frame.source_pose,*publication);
#ifdef EVRM_DEV_HELPER
        if(replay.job){
            replay.job->contact=publication->secondary_mode;
            replay.job->mode_ready.store(true,std::memory_order_release);
        }
#endif
        if(!native_skin_asset){
            auto asset=std::make_shared<NativeSkinAsset>(make_native_skin_asset(avatar,pose));
            if(!*asset)throw std::runtime_error("Native skin asset: "+asset->error);
            native_skin_asset=std::move(asset);
        }
        auto skinning=std::make_shared<NativeSkinPose>(make_native_skin_pose(native_skin_asset,pose));
        if(!*skinning)throw std::runtime_error("Native skin pose: "+skinning->error);
        publication->geometry=native_skin_asset->layout;publication->skinning=std::move(skinning);
        apply_native_mouth_weights(*publication,subject.empty()?current_mouth:
            remote?remote->lookup(identity):MouthSnapshot{},mouth_strength);
#ifdef EVRM_DEV_HELPER
        if(replay.job){
            replay.job->reference=std::move(pose);replay.job->reference_hands=publication->tool_hands;
            replay.job->reference_skin=publication->skinning;publication->dev_shadow=replay.job->stamp;
            replay.job->reference_ready.store(true,std::memory_order_release);
        }
#endif
        const auto finished=std::chrono::steady_clock::now();
        const auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
        timings[2]+=ms(started,identified);timings[3]+=ms(identified,posed);timings[4]+=ms(posed,finished);
        return publication;
    }
};
struct AvatarRenderer::Impl {
#ifdef EVRM_DEV_HELPER
    std::unique_ptr<DevPoseWorker> shadow;
    bool shadow_checked=false;
#endif
    DevPoseWorker* pose_observer()noexcept{
#ifdef EVRM_DEV_HELPER
        if(!shadow_checked){
            shadow_checked=true;
            try{
                wchar_t exe[32768];const auto size=GetModuleFileNameW(nullptr,exe,32768);
                if(!size||size>=32768)return nullptr;
                std::ifstream marker(std::filesystem::path(exe).parent_path()/L"EnshroudedVRM/Runtime/pose-shadow.mode",std::ios::binary);
                std::string value;std::getline(marker,value);
                if(value=="observe-v1")shadow=std::make_unique<DevPoseWorker>();
            }catch(...){}
        }
        return shadow.get();
#else
        return nullptr;
#endif
    }
    VkDevice device{};
    std::mutex resource_mutex;
    std::unique_ptr<AvatarCpuModel> model,staged_model;
    AvatarCandidatePtr staged;
    std::string staged_failure;
    bool staged_gpu_ready=false;
    std::shared_ptr<const NativeAvatarPublication> staged_publication;
    struct PlayerModelState {
        std::unique_ptr<AvatarCpuModel> model,staged_model;
        AvatarCandidatePtr staged;
        std::string staged_failure;
        bool staged_gpu_ready=false;
        std::shared_ptr<const NativeAvatarPublication> staged_publication;
    };
    std::map<std::string,PlayerModelState> players;
    std::unique_ptr<EnshroudedBridge> bridge;
    std::atomic<bool> active{false};
    std::shared_ptr<const NativeAvatarPublication> publication;
    remote_voice::RenderFrame remote_frame;
    MouthSnapshot current_mouth;
    float mouth_strength=.85f;
    float debug_offset=0.75f;
    std::string last_error;
    FallbackEpisodes pose_gaps;
    uint64_t frame_count=0,capture_sequence=0;
    std::array<double,5> timings{};
    unsigned native_timing_count=0;
    void report(const std::string& error) {if(error!=last_error){log_event("avatar.unavailable "+error);last_error=error;}}
};
AvatarRenderer::AvatarRenderer(VkDevice device):impl(std::make_unique<Impl>()) {
    const auto& startup=runtime_startup_context();
    if(!startup.ready()||!startup.bridge)return;
    impl->device=device;
    impl->bridge=std::make_unique<EnshroudedBridge>(*startup.bridge);
    if(!impl->bridge->ready())throw std::runtime_error("Game pose profile: "+impl->bridge->error());
    std::shared_ptr<const PreparedAvatar> initial;
    if(auto* service=avatar_runtime_service();service&&service->replacement_enabled())initial=service->active();
    if(initial)impl->model=std::make_unique<AvatarCpuModel>(initial);
    impl->active=true;
    if(initial)log_event_lazy([&]{return "avatar.cpu-ready title="+initial->name+" vertices="+std::to_string(initial->asset->vertex_count);});
    log_event("avatar.skinning mode=gpu");
    initialize_avatar_runtime(std::move(initial));
}
AvatarRenderer::~AvatarRenderer()=default;
bool AvatarRenderer::enabled() const{return impl->active;}
std::shared_ptr<const NativeAvatarPublication> AvatarRenderer::native_publication()const noexcept {
    try {std::lock_guard<std::mutex> resources(impl->resource_mutex);
        if(!impl->publication)return {};
        auto* service=avatar_runtime_service();
        const auto appearance=[&](const NativeAvatarPublication& publication){
            const PreparedAvatar* model=nullptr;std::shared_ptr<const PreparedAvatar> prepared;
            if(publication.subject.empty()&&impl->model)prepared=impl->model->prepared;
            else {const auto found=impl->players.find(publication.subject);if(found!=impl->players.end()&&found->second.model)prepared=found->second.model->prepared;}
            model=prepared.get();
            if(service&&model&&model->asset==publication.asset)return service->appearance_for(prepared);
            return publication.appearance;
        };
        const auto revise=[&](const std::shared_ptr<const NativeAvatarPublication>& source){
            auto view=std::make_shared<NativeAvatarPublication>(*source);view->appearance=appearance(*source);view->additional_subjects.clear();
            for(const auto& child:source->additional_subjects){auto leaf=std::make_shared<NativeAvatarPublication>(*child);leaf->appearance=appearance(*child);view->additional_subjects.push_back(std::move(leaf));}
            return view;
        };
        auto root=revise(impl->publication);root->additional_views.clear();
        for(const auto& view:impl->publication->additional_views)root->additional_views.push_back(revise(view));
        return root;
    }catch(...){return{};}
}
std::shared_ptr<const PreparedAvatar> AvatarRenderer::prepared_model()const noexcept {
    try{std::lock_guard<std::mutex> guard(impl->resource_mutex);return impl->model?impl->model->prepared:nullptr;}catch(...){return {};}
}
bool AvatarRenderer::stage_candidate(const AvatarCandidatePtr& candidate,bool ready,std::string& error)noexcept {
    try{std::lock_guard<std::mutex> guard(impl->resource_mutex);
        impl->staged_publication.reset();impl->staged_gpu_ready=ready;
        if(!candidate){impl->staged.reset();impl->staged_model.reset();impl->staged_failure.clear();return true;}
        if(!impl->bridge){error="Live switching requires native GPU rendering";return false;}
        if(!impl->staged||impl->staged->generation!=candidate->generation||impl->staged->model!=candidate->model){
            auto model=std::make_unique<AvatarCpuModel>(candidate->model);
            impl->staged=candidate;impl->staged_model=std::move(model);impl->staged_failure.clear();
        }
        if(!impl->staged_failure.empty()){error=impl->staged_failure;return false;}
        return true;
    }catch(const std::exception& failure){try{error=failure.what();}catch(...){}return false;}catch(...){return false;}
}
bool AvatarRenderer::commit_candidate(const AvatarCandidate& candidate,std::uint64_t epoch)noexcept {
    try{std::lock_guard<std::mutex> guard(impl->resource_mutex);
        const auto waiting=[&](const char* reason){observe_avatar_loading(candidate.generation,AvatarLoadStage::Renderer,"waiting",reason);return false;};
        if(!impl->staged)return waiting("staged-candidate-missing");
        if(impl->staged->generation!=candidate.generation||impl->staged->model!=candidate.model)return waiting("staged-candidate-mismatch");
        if(!impl->staged_gpu_ready)return waiting("gpu-upload-pending");
        if(!impl->staged_model)return waiting("staged-model-missing");
        if(!impl->staged_failure.empty())return waiting("staged-pose-failed");
        const char* pose_failure=nullptr;
        if(!avatar_switch_pose_matches(impl->staged_publication,*candidate.model,epoch,GetTickCount64(),&pose_failure))return waiting(pose_failure);
        auto publication=replace_native_publication_subject(impl->publication,impl->staged_publication);if(!publication)return false;
        impl->model.swap(impl->staged_model);impl->publication=std::move(publication);
        impl->staged.reset();impl->staged_model.reset();impl->staged_publication.reset();impl->staged_gpu_ready=false;impl->active=true;return true;
    }catch(...){return false;}
}
bool AvatarRenderer::before_present(VkQueue queue,const VkPresentInfoKHR& present,GpuProbe& probe,GraphicsState& graphics,bool& consumed,uint64_t source_buffer_epoch,std::shared_ptr<const NativePoseOwner> pose_owner) noexcept {
    return before_present_players(queue,present,probe,graphics,consumed,source_buffer_epoch,{{"",std::move(pose_owner)}});
}
std::shared_ptr<const PreparedAvatar> AvatarRenderer::prepared_player_model(const std::string& subject)const noexcept {
    if(subject.empty())return prepared_model();
    try{std::lock_guard<std::mutex> guard(impl->resource_mutex);const auto found=impl->players.find(subject);
        return found==impl->players.end()||!found->second.model?nullptr:found->second.model->prepared;
    }catch(...){return {};}
}
bool AvatarRenderer::stage_player_candidate(const AvatarCandidatePtr& candidate,bool ready,std::string& error)noexcept {
    if(!candidate||candidate->subject.empty())return stage_candidate(candidate,ready,error);
    try{std::lock_guard<std::mutex> guard(impl->resource_mutex);
        if(!impl->bridge||!candidate->model){error="Live switching requires a prepared native model";return false;}
        auto found=impl->players.find(candidate->subject);
        if(found==impl->players.end()){
            if(native_player_limit_exceeded(impl->players.size()+1,15)){error="Player rendering capacity reached";return false;}
            found=impl->players.emplace(candidate->subject,decltype(impl->players)::mapped_type{}).first;
        }
        auto& state=found->second;state.staged_publication.reset();state.staged_gpu_ready=ready;
        if(!state.staged||state.staged->generation!=candidate->generation||state.staged->model!=candidate->model){
            auto model=std::make_unique<AvatarCpuModel>(candidate->model);
            state.staged=candidate;state.staged_model=std::move(model);state.staged_failure.clear();
        }
        if(!state.staged_failure.empty()){error=state.staged_failure;return false;}
        return true;
    }catch(const std::exception& failure){try{error=failure.what();}catch(...){}return false;}catch(...){return false;}
}
bool AvatarRenderer::commit_player_candidate(const AvatarCandidate& candidate,std::uint64_t epoch)noexcept {
    if(candidate.subject.empty())return commit_candidate(candidate,epoch);
    try{std::lock_guard<std::mutex> guard(impl->resource_mutex);auto found=impl->players.find(candidate.subject);
        if(found==impl->players.end()||!candidate.model)return false;
        auto& state=found->second;
        const auto waiting=[&](const char* reason){observe_avatar_loading(candidate.generation,AvatarLoadStage::Renderer,"waiting",reason);return false;};
        if(!state.staged)return waiting("staged-candidate-missing");
        if(state.staged->subject!=candidate.subject||state.staged->generation!=candidate.generation||state.staged->model!=candidate.model)return waiting("staged-candidate-mismatch");
        if(!state.staged_gpu_ready)return waiting("gpu-upload-pending");
        if(!state.staged_model)return waiting("staged-model-missing");
        if(!state.staged_failure.empty())return waiting("staged-pose-failed");
        const char* pose_failure=nullptr;
        if(!avatar_switch_player_pose_matches(state.staged_publication,candidate.subject,candidate.generation,*candidate.model,epoch,GetTickCount64(),&pose_failure))return waiting(pose_failure);
        auto publication=replace_native_publication_subject(impl->publication,state.staged_publication);if(!publication)return false;
        state.model.swap(state.staged_model);impl->publication=std::move(publication);state.staged.reset();state.staged_model.reset();state.staged_publication.reset();state.staged_gpu_ready=false;impl->active=true;return true;
    }catch(...){return false;}
}
void AvatarRenderer::retain_player_models(const std::vector<AvatarSubjectSelection>& targets)noexcept {
    try{std::lock_guard<std::mutex> guard(impl->resource_mutex);
        if(native_player_limit_exceeded(targets.size()))return;
        const auto clear_local_stage=[&]{impl->staged.reset();impl->staged_model.reset();impl->staged_publication.reset();impl->staged_failure.clear();impl->staged_gpu_ready=false;};
        try{
            const auto target_for=[&](const std::string& subject){
                const AvatarSubjectSelection* found=nullptr;
                for(const auto& target:targets)if(target.subject==subject){if(found)return static_cast<const AvatarSubjectSelection*>(nullptr);found=&target;}
                return found;
            };
            const auto candidate_matches=[](const AvatarCandidatePtr& candidate,const AvatarSubjectSelection* target){
                if(!candidate||!target||!target->replacement_enabled||candidate->subject!=target->subject)return false;
                const auto current=target->candidate?target->candidate:target->selection;
                return current&&candidate->generation==current->generation&&candidate->model==current->model;
            };
            const auto publication_matches=[&](const NativeAvatarPublication& publication,bool staged){
                const auto* target=target_for(publication.subject);if(!target||!target->replacement_enabled)return false;
                const auto candidate=staged&&target->candidate?target->candidate:target->selection;
                const auto model=staged?(candidate?candidate->model:nullptr):target->model;
                const auto generation=candidate?candidate->generation:0;
                return model&&publication.asset==model->asset&&publication.assignment_generation==generation&&
                    publication.player_identity.account==target->identity.account&&publication.player_identity.entity_id==target->identity.entity_id&&
                    publication.player_identity.connection==target->identity.connection&&publication.player_identity.local==target->identity.local;
            };
            const auto* local=target_for("");
            if(!candidate_matches(impl->staged,local))clear_local_stage();
            else impl->staged_publication=retain_native_publication_subjects(impl->staged_publication,[&](const auto& p){return p.subject.empty()&&publication_matches(p,true);});
            for(auto it=impl->players.begin();it!=impl->players.end();){
                const auto* target=target_for(it->first);
                if(!target||!target->replacement_enabled){it=impl->players.erase(it);continue;}
                auto& state=it->second;
                if(state.model&&state.model->prepared!=target->model)state.model.reset();
                if(!candidate_matches(state.staged,target)){
                    state.staged.reset();state.staged_model.reset();state.staged_publication.reset();state.staged_failure.clear();state.staged_gpu_ready=false;
                }else state.staged_publication=retain_native_publication_subjects(state.staged_publication,[&](const auto& p){return p.subject==it->first&&publication_matches(p,true);});
                if(!state.model&&!state.staged_model)it=impl->players.erase(it);else ++it;
            }
            impl->publication=retain_native_publication_subjects(impl->publication,[&](const auto& p){return publication_matches(p,false);});
        }catch(...){impl->players.clear();impl->publication.reset();clear_local_stage();}
    }catch(...){}
}
bool AvatarRenderer::before_present_players(VkQueue queue,const VkPresentInfoKHR& present,GpuProbe& probe,GraphicsState& graphics,bool& consumed,
    std::uint64_t source_buffer_epoch,const std::vector<NativePlayerPoseOwner>& player_owners,
    const remote_voice::RenderFrame* remote)noexcept {
    consumed=false;if(!enabled()||present.swapchainCount!=1)return false;
    try {
        std::lock_guard<std::mutex> resources(impl->resource_mutex);
        const auto previous=impl->publication;
        auto* service=avatar_runtime_service();
        const auto selected_subjects=service?service->subjects():nullptr;
        std::map<std::string,const AvatarSubjectSelection*> selections;
        if(selected_subjects){if(native_player_limit_exceeded(selected_subjects->size()))return false;
            for(const auto& target:*selected_subjects)if(!selections.emplace(target.subject,&target).second)return false;}
        std::map<std::string,std::shared_ptr<const NativePoseOwner>> owners;
        if(native_player_limit_exceeded(player_owners.size()))return false;
        for(const auto& value:player_owners)if(!owners.emplace(value.subject,value.owner).second)return false;
        const auto owner_for=[&](const std::string& subject){const auto found=owners.find(subject);return found==owners.end()?std::shared_ptr<const NativePoseOwner>{}:found->second;};
        const auto target_for=[&](const std::string& subject){const auto found=selections.find(subject);return found==selections.end()?static_cast<const AvatarSubjectSelection*>(nullptr):found->second;};
        const auto target_enabled=[&](const std::string& subject){const auto* target=target_for(subject);return target?target->replacement_enabled:!service&&subject.empty();};
        const auto identity_for=[&](const std::string& subject){const auto* target=target_for(subject);return target?target->identity:NativePlayerIdentity{};};
        const auto generation_for=[&](const std::string& subject){const auto* target=target_for(subject);return target&&target->selection?target->selection->generation:std::uint64_t{0};};
        for(auto it=impl->players.begin();it!=impl->players.end();){
            const auto* target=target_for(it->first);
            if(!target||!target->replacement_enabled||(!target->model&&!target->candidate)){it=impl->players.erase(it);continue;}
            auto& state=it->second;state.staged_publication.reset();
            const auto requested=target->candidate?target->candidate:target->selection;
            if(state.staged&&(!requested||state.staged->generation!=requested->generation||state.staged->model!=requested->model)){
                state.staged.reset();state.staged_model.reset();state.staged_failure.clear();state.staged_gpu_ready=false;}
            ++it;
        }
        if(selected_subjects)for(const auto& target:*selected_subjects){
            if(target.subject.empty()||!target.replacement_enabled||!target.model)continue;
            auto& state=impl->players[target.subject];
            if(!state.model||state.model->prepared!=target.model)state.model=std::make_unique<AvatarCpuModel>(target.model);
        }
        impl->staged_publication.reset();
        GpuSnapshot snapshot;
        FallbackCaptureMetadata capture_facts;
        FallbackPoseDiagnostics pose_diagnostics;
        auto outcome=track_fallback_outcome([&](bool success,const char* phase){
            if(!success&&!pose_diagnostics.failed())pose_diagnostics.record(capture_facts,phase,impl->last_error.c_str());
            const auto now=GetTickCount64();
            const auto emit=[&](const FallbackEvent& event,const FallbackCaptureMetadata& facts,const char* failed_phase,const char* reason){
                if(!event.emit)return;
                log_event_lazy([&]{
                const bool recovered=!pose_diagnostics.failed();
                return std::string(recovered?"avatar-fallback.pose-recovered":"avatar-fallback.pose-gap")+
                    " episode="+std::to_string(event.episode)+" failures="+std::to_string(event.failures)+" gap-ms="+std::to_string(event.elapsed_ms)+
                    " suppressed-episodes="+std::to_string(event.suppressed_episodes)+" phase="+failed_phase+
                    " reason="+reason+" roles="+std::to_string(facts.roles)+" view="+std::to_string(facts.view_index)+
                    " publication="+std::to_string(bool(impl->publication))+" partial="+std::to_string(success&&pose_diagnostics.failed())+
                    " retained-views="+std::to_string(pose_diagnostics.retained_views)+
                    " async="+std::to_string(facts.asynchronous)+" pending="+std::to_string(probe.async_frame_scheduled(queue))+
                    " epoch="+std::to_string(source_buffer_epoch)+" captured-epoch="+std::to_string(facts.source_epoch)+
                    " previous-epoch="+std::to_string(previous?previous->source_buffer_epoch:0)+
                    " previous-age-ms="+std::to_string(previous&&now>=previous->published_milliseconds?now-previous->published_milliseconds:UINT64_MAX)+
                    " captured-age-ms="+std::to_string(facts.captured_milliseconds&&now>=facts.captured_milliseconds?now-facts.captured_milliseconds:UINT64_MAX)+
                    " previous-serial="+std::to_string(previous?previous->serial:0)+fallback_event_summary(event);
                });
            };
            if(pose_diagnostics.failed())for(unsigned n=0;n<pose_diagnostics.count;++n){const auto& failure=pose_diagnostics.failures[n];
                emit(impl->pose_gaps.failure(now,1ull<<failure.capture.view_index,failure.reason.data(),failure.detail.data(),failure.capture.view_index),failure.capture,failure.phase,failure.reason.data());}
            else emit(impl->pose_gaps.recovery(now),capture_facts,phase,"none");
        });
        try {
        outcome.phase="presentation";
        impl->current_mouth=selected_voice_mouth_snapshot();
        impl->mouth_strength=mod_settings_snapshot().strength/100.f;
        impl->publication.reset();
        const auto capture_sequence=++impl->capture_sequence;
        const auto depth=graphics.scene_depth();const auto swapchain=graphics.swapchain(present.pSwapchains[0]);
        if(!depth||swapchain.images.empty()){impl->report("Scene depth/swapchain not ready");return false;}
        const auto started=std::chrono::steady_clock::now();
        auto limits=impl->bridge->readback_limits();
        const bool capture_anchor=probe.player_anchor_capture_enabled();
        if(capture_anchor)limits["player_anchor"]=2048;
        const auto hold=[&](const std::shared_ptr<const NativeAvatarPublication>& source){
            if(!source||!native_publication_subjects_valid(source))return std::shared_ptr<NativeAvatarPublication>{};
            const auto cohort_serial=++impl->frame_count;
            std::shared_ptr<NativeAvatarPublication> group;
            std::vector<std::shared_ptr<const NativeAvatarPublication>> subjects{source};
            subjects.insert(subjects.end(),source->additional_subjects.begin(),source->additional_subjects.end());
            for(const auto& subject:subjects){
                if(!target_enabled(subject->subject)||subject->assignment_generation!=generation_for(subject->subject))continue;
                AvatarCpuModel* model=nullptr;
                if(subject->subject.empty())model=impl->model.get();
                else {const auto found=impl->players.find(subject->subject);if(found!=impl->players.end())model=found->second.model.get();}
                if(!model||model->native_asset!=subject->asset)continue;
                const auto current_owner=owner_for(subject->subject);
                if(subject->pose_owner){
                    if(!current_owner||!same_native_owner_selection(subject->pose_owner->candidate,current_owner->candidate)||
                        !same_native_pose_allocation(subject->pose_owner->source,current_owner->source))continue;
                }else if(!subject->subject.empty())continue;
                const auto identity=identity_for(subject->subject);
                if(subject->player_identity.account!=identity.account||subject->player_identity.connection!=identity.connection||subject->player_identity.entity_id!=identity.entity_id)continue;
                auto leaf=std::make_shared<NativeAvatarPublication>(*subject);leaf->additional_subjects.clear();leaf->additional_views.clear();
                std::uint64_t owner=0,observed=0;
                const auto raw=read_native_hand_contact_mode(*leaf,GetTickCount64(),owner,&observed);
                model->motion(leaf->source_instances).contact.observe(raw,leaf->published_milliseconds,observed,owner,source_buffer_epoch);
                auto value=hold_native_contact_publication(leaf,source_buffer_epoch,GetTickCount64(),cohort_serial,raw,owner);
                if(!value)continue;
                auto result=std::make_shared<NativeAvatarPublication>(*value);result->presentation_serial=capture_sequence;
                apply_native_mouth_weights(*result,result->subject.empty()?impl->current_mouth:
                    remote?remote->lookup(identity):MouthSnapshot{},impl->mouth_strength);
                if(service)result->appearance=service->appearance_for(model->prepared);
                if(!group)group=std::move(result);else group->additional_subjects.push_back(std::move(result));
            }
            if(group)++pose_diagnostics.retained_views;
            return group;
        };
        if(source_buffer_epoch&&!capture_anchor) {
            outcome.phase="async-capture";
            probe.configure_async(queue,limits);
            snapshot=probe.poll_async(queue);
            capture_facts.observe(snapshot);
            if(snapshot.asynchronous&&snapshot.source_epoch!=source_buffer_epoch)snapshot={};
            if(snapshot.buffers.empty()&&probe.async_frame_scheduled(queue)) {
                if(auto held=retain_native_publication_views({},previous,hold)){
                    impl->publication=std::move(held);outcome.phase="held-pending";outcome.succeeded=true;return true;
                }
                impl->report("Buffered pose pending; no current pose to hold");return false;
            }
        }
        if(snapshot.buffers.empty()) {
            outcome.phase="sync-capture";
            const auto sampled_ms=GetTickCount64();
            snapshot=probe.readback(queue,limits,false,present.waitSemaphoreCount,present.pWaitSemaphores,&consumed);
            snapshot.source_epoch=source_buffer_epoch;snapshot.captured_milliseconds=sampled_ms;
            capture_facts.observe(snapshot);
        }
        const auto copied=std::chrono::steady_clock::now();
        if(capture_anchor)probe.capture_snapshot(snapshot,capture_sequence);
        outcome.phase="view-budget";
        if(snapshot.additional_views.size()>3){impl->report("Native view budget exceeded");return false;}
        auto children=std::move(snapshot.additional_views);snapshot.additional_views.clear();
        std::vector<GpuSnapshot> views;views.push_back(std::move(snapshot));
        for(auto& child:children){if(!child.additional_views.empty()){impl->report("Nested native views");return false;}views.push_back(std::move(child));}
        // On every exit, where the views would be freed, hand their byte storage back.
        struct ReturnStorage{GpuProbe& probe;std::vector<GpuSnapshot>& consumed;~ReturnStorage(){probe.recycle(consumed);}} return_storage{probe,views};
        std::shared_ptr<NativeAvatarPublication> root,staged_root;
        std::set<std::uint64_t> sources;
        unsigned view_index=0;
        for(auto& view:views){
            bool candidate_source_valid=false;
            std::string failure_detail;
            if(!view.asynchronous)view.source_epoch=source_buffer_epoch;
            if(!view.captured_milliseconds)view.captured_milliseconds=views.front().captured_milliseconds;
            capture_facts.observe(view,view_index++);
            try{
                outcome.phase="view-admission";
                const auto source=native_view_instance_source(view);
                if(!sources.insert(source).second)throw std::runtime_error("Duplicate native view allocation");
                if(view.source_epoch!=source_buffer_epoch)throw std::runtime_error("Native view source epoch changed");
#ifdef EVRM_DEV_HELPER
                dev_helper_observe_capture_resources(view,std::uint64_t(reinterpret_cast<std::uintptr_t>(impl->device)));
#endif
                outcome.phase="view-pose";
                const auto cohort_serial=++impl->frame_count;
                std::shared_ptr<NativeAvatarPublication> group;
                const auto append=[&](std::shared_ptr<NativeAvatarPublication> publication){
                    if(!group)group=std::move(publication);else group->additional_subjects.push_back(std::move(publication));
                };
                const auto appearance=[&](AvatarCpuModel& model){return service?service->appearance_for(model.prepared):std::shared_ptr<const AvatarAppearance>{};};
                if(impl->model&&target_enabled(""))try{append(impl->model->build_native_view(impl->pose_observer(),view,cohort_serial,capture_sequence,
                    *impl->bridge,impl->current_mouth,impl->mouth_strength,impl->debug_offset,impl->timings,true,nullptr,owner_for(""),&failure_detail,
                    "",identity_for(""),generation_for(""),appearance(*impl->model)));
                }catch(const std::exception& error){pose_diagnostics.record(capture_facts,outcome.phase,error.what(),failure_detail.c_str());impl->report("View pose: "+std::string(error.what()));}
                for(auto& item:impl->players){auto& state=item.second;
                    if(!state.model||!target_enabled(item.first)||!owner_for(item.first))continue;
                    try{append(state.model->build_native_view(impl->pose_observer(),view,cohort_serial,capture_sequence,
                        *impl->bridge,MouthSnapshot{},impl->mouth_strength,impl->debug_offset,impl->timings,false,nullptr,owner_for(item.first),nullptr,
                        item.first,identity_for(item.first),generation_for(item.first),appearance(*state.model),remote));
                    }catch(const std::exception&){/* An off-screen/unavailable subject stays native. */}
                }
                if(group&&!native_publication_subjects_valid(group))group.reset();
                if(group){if(!root)root=std::move(group);else root->additional_views.push_back(std::move(group));}
                if(impl->staged_gpu_ready&&impl->staged_model&&target_enabled("")){
                    std::string staged_detail;
                    try{auto candidate=impl->staged_model->build_native_view(impl->pose_observer(),view,cohort_serial,capture_sequence,
                        *impl->bridge,impl->current_mouth,impl->mouth_strength,impl->debug_offset,impl->timings,false,&candidate_source_valid,owner_for(""),&staged_detail,
                        "",identity_for(""),impl->staged?impl->staged->generation:0,appearance(*impl->staged_model));
                        observe_avatar_loading(impl->staged?impl->staged->generation:0,AvatarLoadStage::Pose,"ready");
                        if(!staged_root)staged_root=std::move(candidate);else staged_root->additional_views.push_back(std::move(candidate));
                    }catch(const std::exception& error){observe_avatar_loading(impl->staged?impl->staged->generation:0,AvatarLoadStage::PoseError,"pose-rejected",error.what(),candidate_source_valid,staged_detail);if(candidate_source_valid)impl->staged_failure=std::string("Model cannot use the current game pose: ")+error.what();}
                }
                for(auto& item:impl->players){auto& state=item.second;
                    if(!state.staged_gpu_ready||!state.staged_model||!state.staged||!target_enabled(item.first)||!owner_for(item.first))continue;
                    bool source_valid=false;
                    try{auto candidate=state.staged_model->build_native_view(impl->pose_observer(),view,cohort_serial,capture_sequence,
                        *impl->bridge,MouthSnapshot{},impl->mouth_strength,impl->debug_offset,impl->timings,false,&source_valid,owner_for(item.first),nullptr,
                        item.first,identity_for(item.first),state.staged->generation,appearance(*state.staged_model),remote);
                        if(!state.staged_publication)state.staged_publication=std::move(candidate);
                        else {auto combined=std::make_shared<NativeAvatarPublication>(*state.staged_publication);combined->additional_views.push_back(std::move(candidate));state.staged_publication=std::move(combined);}
                    }catch(const std::exception& error){observe_avatar_loading(state.staged?state.staged->generation:0,AvatarLoadStage::PoseError,"pose-rejected",error.what(),source_valid);if(source_valid)state.staged_failure="Model cannot use the current game pose";}
                }
            }catch(const std::exception& error){pose_diagnostics.record(capture_facts,outcome.phase,error.what(),failure_detail.c_str());impl->report("View pose: "+std::string(error.what()));}
        }
        impl->staged_publication=std::move(staged_root);
        outcome.phase="retain-views";
        impl->publication=retain_native_publication_views(root,previous,[&](const auto& view){
            return sources.count(view->source_instances)?std::shared_ptr<NativeAvatarPublication>{}:hold(view);
        });
        if(!impl->publication)return false;
        const auto finished=std::chrono::steady_clock::now();
        impl->timings[0]+=std::chrono::duration<double,std::milli>(finished-started).count();
        impl->timings[1]+=std::chrono::duration<double,std::milli>(copied-started).count();
        if(++impl->native_timing_count==300){std::string detail="avatar.native-timing-ms total,readback,identify,retarget,geometry=";
            for(auto value:impl->timings)detail+=std::to_string(value/impl->native_timing_count)+",";
            log_event(detail);impl->timings={};impl->native_timing_count=0;}
        if(impl->frame_count<=4||impl->frame_count%300==0)log_event("avatar.native-pose-published count="+std::to_string(impl->frame_count)+" views="+std::to_string(1+impl->publication->additional_views.size()));
        impl->last_error.clear();outcome.succeeded=true;return true;
        }catch(const std::exception& error){pose_diagnostics.record(capture_facts,outcome.phase,error.what());impl->report(error.what());impl->active=false;return false;}
        catch(...){pose_diagnostics.record(capture_facts,outcome.phase,"Unknown renderer failure");impl->report("Unknown renderer failure");impl->active=false;return false;}
    }catch(const std::exception& error){impl->report(error.what());impl->active=false;return false;}catch(...){impl->report("Unknown renderer failure");impl->active=false;return false;}
}
std::optional<remote_voice::RenderFrame> AvatarRenderer::remote_mouths(const std::vector<AvatarSubjectSelection>* roster)noexcept {
    auto* worker=remote_voice::frame();
    if(!worker)return std::nullopt;
    return impl->remote_frame.update(worker,impl->active?roster:nullptr);
}
ModMouthSupport AvatarRenderer::mouth_support()const noexcept {
    try{std::lock_guard<std::mutex> guard(impl->resource_mutex);
        if(!impl->active||!impl->model||!impl->model->avatar.vertex_count)return ModMouthSupport::NoAvatar;
        if(!impl->model->avatar.mouth)return ModMouthSupport::NoShapes;
        if(impl->model->native_skin_asset&&!impl->model->native_skin_asset->mouth)return ModMouthSupport::Unavailable;
        return impl->model->avatar.mouth->available==31?ModMouthSupport::Ready:ModMouthSupport::Partial;
    }catch(...){return ModMouthSupport::Unavailable;}
}
}
