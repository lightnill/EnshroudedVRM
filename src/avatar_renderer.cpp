#include "avatar_load_diagnostics.hpp"
#define VK_NO_PROTOTYPES
#include "runtime_log.hpp"
#include "debug_report_sources.hpp"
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
#include "mod_settings_service.hpp"
#include "fallback_diagnostics.hpp"
#include "avatar_runtime.hpp"
#include "standalone_startup.hpp"
#include "avatar_switch_transaction.hpp"
#include "native_surface_material.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <set>
#include <mutex>
#include <chrono>
#include <charconv>
#include <limits>
#include <type_traits>

namespace evrm {
namespace {
std::wstring env(const wchar_t* name) {
    const auto count=GetEnvironmentVariableW(name,nullptr,0);if(!count||count>32768)return{};
    std::wstring value(count,L'\0');const auto n=GetEnvironmentVariableW(name,value.data(),count);
    if(!n||n>=count)return{};
    value.resize(n);
    return value;
}
void check(VkResult result,const char* operation) {if(result!=VK_SUCCESS)throw std::runtime_error(std::string(operation)+": "+std::to_string(result));}
vrm::Matrix product(const vrm::Matrix& a,const vrm::Matrix& b) {
    vrm::Matrix out{};for(int c=0;c<4;++c)for(int r=0;r<4;++r)for(int k=0;k<4;++k)out[c*4+r]+=a[k*4+r]*b[c*4+k];return out;
}
std::array<float,3> transform(const vrm::Matrix& m,const std::array<float,3>& v,float w) {
    return {m[0]*v[0]+m[4]*v[1]+m[8]*v[2]+m[12]*w,
            m[1]*v[0]+m[5]*v[1]+m[9]*v[2]+m[13]*w,
            m[2]*v[0]+m[6]*v[1]+m[10]*v[2]+m[14]*w};
}
std::vector<uint32_t> shader_file(const std::filesystem::path& path) {
    std::ifstream file(path,std::ios::binary|std::ios::ate);if(!file)throw std::runtime_error("Missing avatar shader");
    const auto size=file.tellg();if(size<20||size>1048576||size%4)throw std::runtime_error("Invalid avatar shader length");
    std::vector<uint32_t> words(static_cast<std::size_t>(size)/4);file.seekg(0);file.read(reinterpret_cast<char*>(words.data()),size);
    if(!file||words[0]!=0x07230203)throw std::runtime_error("Invalid avatar SPIR-V");
    return words;
}
struct GpuVertex {float position[3],normal[3],uv[2];};
struct FrameConstants {float rows[16];float screen[4];};
struct MaterialConstants {float color[4];float cutoff;uint32_t alpha,unlit,gamma;};
struct Buffer {VkBuffer handle{};VkDeviceMemory memory{};VkDeviceSize size{};void* mapped{};};
struct Image {VkImage handle{};VkDeviceMemory memory{};VkImageView view{};};
struct Draw {std::size_t node{},primitive{},first_vertex{},first_index{},index_count{};int material=-1;};
template<class T> void trace_number(std::string& line,T value) {
    char text[64];
    const auto result=[&] {
        if constexpr(std::is_floating_point_v<T>) {
            if(!std::isfinite(value))throw std::runtime_error("Nonfinite trace value");
            return std::to_chars(text,text+sizeof text,value,std::chars_format::general,std::numeric_limits<T>::max_digits10);
        } else return std::to_chars(text,text+sizeof text,value);
    }();
    if(result.ec!=std::errc{})throw std::runtime_error("Trace number overflow");
    line.append(text,result.ptr);
}
template<class T,std::size_t N> void trace_array(std::string& line,const std::array<T,N>& values) {
    line+='[';for(std::size_t i=0;i<N;++i){if(i)line+=',';trace_number(line,values[i]);}line+=']';
}
void trace_semantic(std::string& line,const std::string& name) {
    if(name.empty()||name.size()>64||!std::all_of(name.begin(),name.end(),[](unsigned char c){return(c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_';}))
        throw std::runtime_error("Invalid trace semantic");
    line+='"';line+=name;line+="\":";
}
struct PlayerTrace {
    using Clock=std::chrono::steady_clock;
    Clock::time_point next_poll{};
    HANDLE output=INVALID_HANDLE_VALUE;
    unsigned samples=0;
    bool requested=false;
    void finish(const char* status) noexcept {
        if(!requested)return;
        const bool closed=output==INVALID_HANDLE_VALUE||CloseHandle(output)!=0;
        output=INVALID_HANDLE_VALUE;requested=false;
        try{log_event("avatar.trace.end frames="+std::to_string(samples)+" status="+(closed?status:"close-error"));}catch(...){}
    }
    void sample(uint64_t frame_number,const PlayerFrame& frame,const vrm::RetargetResult& pose,const vrm::Avatar& avatar) noexcept {
        try {
            const auto now=Clock::now();
            if(output==INVALID_HANDLE_VALUE) {
                if(now<next_poll)return;
                next_poll=now+std::chrono::seconds(1);
                const auto configured=env(L"ENSHROUDED_VRM_CAPTURE_DIR");if(configured.empty())return;
                const auto directory=std::filesystem::path(configured),marker=directory/L"trace-player.request";
                std::error_code error;
                if(!std::filesystem::is_regular_file(marker,error)||error)return;
                if(!std::filesystem::remove(marker,error)||error)return;
                requested=true;samples=0;
                const auto stem="trace-player-"+std::to_string(frame_number);
                std::string filename;
                for(unsigned suffix=0;suffix<16;++suffix) {
                    filename=stem+(suffix?"-"+std::to_string(suffix):"")+".jsonl";
                    output=CreateFileW((directory/filename).c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
                    if(output!=INVALID_HANDLE_VALUE)break;
                    if(GetLastError()!=ERROR_FILE_EXISTS&&GetLastError()!=ERROR_ALREADY_EXISTS)break;
                }
                log_event("avatar.trace.begin frame="+std::to_string(frame_number)+" file="+filename);
                if(output==INVALID_HANDLE_VALUE){finish("open-error");return;}
            }
            if(frame.source_pose.current.size()>128||avatar.humanoid.size()>128)throw std::runtime_error("Trace joint limit");
            std::string line;line.reserve(64*1024);
            line="{\"frame\":";trace_number(line,frame_number);
            line+=",\"sample\":";trace_number(line,samples+1);
            line+=",\"timeMs\":";trace_number(line,std::chrono::duration<double,std::milli>(now.time_since_epoch()).count());
            line+=",\"nativeClip\":";trace_array(line,frame.camera_world_to_clip);
            line+=",\"stableClip\":";trace_array(line,frame.camera_stable_world_to_clip);
            line+=",\"jitterUV\":";trace_array(line,frame.camera_jitter_uv);
            line+=",\"actorWorld\":";trace_array(line,frame.actor_world);
            line+=",\"sourcePose\":{";bool first=true;
            for(const auto& joint:frame.source_pose.current){if(!first)line+=',';first=false;trace_semantic(line,joint.first);trace_array(line,joint.second);}
            line+="},\"targetPose\":{";first=true;
            for(const auto& joint:avatar.humanoid){
                if(joint.second<0||static_cast<std::size_t>(joint.second)>=pose.node_world.size())throw std::runtime_error("Invalid trace target joint");
                if(!first)line+=',';
                first=false;trace_semantic(line,joint.first);trace_array(line,pose.node_world[joint.second]);
            }
            line+="}}\n";
            if(line.size()>512*1024)throw std::runtime_error("Trace line limit");
            DWORD written=0;
            if(!WriteFile(output,line.data(),static_cast<DWORD>(line.size()),&written,nullptr)||written!=line.size()){finish("write-error");return;}
            if(++samples==120)finish("complete");
        }catch(...){finish("diagnostic-error");}
    }
    ~PlayerTrace(){finish("shutdown");}
};
}
class DevPoseWorker;
struct AvatarCpuModel {
    std::shared_ptr<const PreparedAvatar> prepared;
    const vrm::Avatar& avatar;
    std::unique_ptr<vrm::SpringBones> springs;
    std::unique_ptr<SecondaryHandContact> secondary_contact;
    SecondaryContactActivation secondary_activation;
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
    std::array<std::uint32_t,3> spring_origin{};
    bool spring_origin_known=false;
    double spring_ms=0,spring_max_offset=0;
    unsigned spring_samples=0,spring_steps=0,spring_resets=0;
    const char* spring_error=nullptr;
    bool native_replacement=false,gpu_skinning=true;
    unsigned pose_ambiguity_diagnostics=0;
    std::array<std::uint64_t,8> pose_ambiguity_keys{};
    std::shared_ptr<const vrm::Avatar> native_asset;
    std::shared_ptr<const NativeSkinAsset> native_skin_asset;
    AvatarCpuModel(std::shared_ptr<const PreparedAvatar> value,bool replacement,bool gpu):
        prepared(std::move(value)),avatar(*prepared->asset),native_replacement(replacement),gpu_skinning(gpu),
        native_asset(prepared->asset),native_skin_asset(prepared->skin){
        if(env(L"ENSHROUDED_VRM_SPRING_BONES")!=L"0"&&!avatar.spring_joints.empty())
            springs=vrm::make_optional_springs(avatar,vrm::SpringMotion::Inertial);
        if(springs&&!springs->ready())springs.reset();
        if(replacement)secondary_contact=std::make_unique<SecondaryHandContact>(avatar);
    }
    void apply_secondary_contact(vrm::RetargetResult&pose,const vrm::SourcePose&source,NativeAvatarPublication&candidate) noexcept {
        if(!native_replacement||!secondary_contact||!secondary_contact->ready())return;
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
        std::array<double,5>& timings,PlayerTrace* trace=nullptr,bool* source_valid=nullptr,
        const std::shared_ptr<const NativePoseOwner>& pose_owner={},std::string* failure_detail=nullptr,
        const std::string& subject={},NativePlayerIdentity identity={},std::uint64_t assignment_generation=0,
        const std::shared_ptr<const AvatarAppearance>& appearance={}) {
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
            if(trace&&pose_ambiguity_diagnostics<8&&!frame.diagnostic.empty()&&frame.error!="No catalog-compatible player parts in capture"){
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
        const auto identified=std::chrono::steady_clock::now();
        vrm::RetargetOptions options;options.align_rest_directions=true;
        options.source_to_avatar_basis=native_avatar_basis(avatar.version);
        options.source_rest_height=frame.source_pose.rest.at("head")[13];options.avatar_rest_height=avatar.nodes[avatar.humanoid.at("head")].world[13];
        if(!std::isfinite(options.source_rest_height)||options.source_rest_height<=0)throw std::runtime_error("Source rest height unavailable");
        const auto source=snapshot.buffers.at("instances").binding.buffer;
        if(!source)throw std::runtime_error("Native instance source unavailable");
        if(source_valid)*source_valid=true;
        bind_motion(reinterpret_cast<std::uintptr_t>(source),selection,snapshot.source_epoch,snapshot.preview_subject);
        (void)observer;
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
        if(native_replacement) {
            std::string reason;
            if(!collect_native_instance_qualifiers(instances->second.bytes.data(),instances->second.bytes.size(),
                publication->parts,publication->instance_qualifiers,reason)) throw std::runtime_error("Native qualifiers: "+reason);
            publication->source_instances=reinterpret_cast<std::uintptr_t>(instances->second.binding.buffer);
            publication->source_instance_offset=instances->second.binding.offset;publication->source_instance_range=instances->second.binding.range;
        }
        if(source_valid)*source_valid=true;
        apply_secondary_contact(pose,frame.source_pose,*publication);
        if(gpu_skinning){
            if(!native_skin_asset){
                auto asset=std::make_shared<NativeSkinAsset>(make_native_skin_asset(avatar,pose));
                if(!*asset)throw std::runtime_error("Native skin asset: "+asset->error);
                native_skin_asset=std::move(asset);
            }
            auto skinning=std::make_shared<NativeSkinPose>(make_native_skin_pose(native_skin_asset,pose));
            if(!*skinning)throw std::runtime_error("Native skin pose: "+skinning->error);
            publication->geometry=native_skin_asset->layout;publication->skinning=std::move(skinning);
        }else{
            auto geometry=std::make_shared<NativeAvatarPose>(make_native_avatar_pose(avatar,pose,nullptr,
                make_native_surface_selection(avatar,publication->appearance.get()).needs_vertices()));
            if(!*geometry)throw std::runtime_error("Native geometry: "+geometry->error);
            publication->geometry=std::move(geometry);
        }
        apply_native_mouth_weights(*publication,subject.empty()?current_mouth:MouthSnapshot{},mouth_strength,gpu_skinning);
        if(subject.empty()&&trace)trace->sample(serial,frame,pose,avatar);
        const auto finished=std::chrono::steady_clock::now();
        const auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
        timings[2]+=ms(started,identified);timings[3]+=ms(identified,posed);timings[4]+=ms(posed,finished);
        return publication;
    }
};
struct AvatarRenderer::Impl {
    DevPoseWorker* pose_observer()noexcept{
        return nullptr;
    }
    VkDevice device{};PFN_vkGetDeviceProcAddr gdpa{};PFN_vkSetDeviceLoaderData set_loader{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::vector<VkQueueFamilyProperties> queue_properties;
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
    std::filesystem::path shader_directory;
    bool active=false,initialized=false;
    bool native_mode=false,native_replacement=false,gpu_skinning=true;
    std::shared_ptr<const NativeAvatarPublication> publication;
    MouthSnapshot current_mouth;
    float mouth_strength=.85f;
    float debug_offset=0.75f;
    std::string last_error;
    FallbackEpisodes pose_gaps;
    uint64_t frame_count=0,capture_sequence=0;
    PlayerTrace player_trace;
    std::array<double,5> timings{};
    unsigned native_timing_count=0;
    VkQueue queue{};uint32_t family=0;
    VkCommandPool command_pool{};VkCommandBuffer command{};
    Buffer vertices,indices,uniform;
    std::vector<Draw> draws;std::size_t vertex_count=0;
    std::vector<Image> textures;Image white,self_depth;
    VkImageView scene_view{};VkImage scene_image{};
    uint64_t scene_generation=0,current_swapchain_generation=0;
    VkSampler depth_sampler{};std::vector<VkSampler> samplers;
    VkDescriptorSetLayout descriptor_layout{};VkDescriptorPool descriptor_pool{};
    std::vector<VkDescriptorSet> descriptor_sets;
    VkPipelineLayout pipeline_layout{};VkPipeline opaque{},blend{};
    VkShaderModule vertex_shader{},fragment_shader{};
    VkRenderPass renderpass{};std::vector<VkImageView> swapchain_views;std::vector<VkFramebuffer> framebuffers;
    VkSwapchainKHR current_swapchain{};VkFormat current_format{};VkExtent2D extent{};
    template<class F> F function(const char* name) const {return reinterpret_cast<F>(gdpa(device,name));}
#define V(name) function<PFN_##name>(#name)
    void report(const std::string& error) {if(error!=last_error){log_event("avatar.unavailable "+error);last_error=error;}}
    uint32_t memory_type(uint32_t bits,VkMemoryPropertyFlags flags) {
        for(uint32_t i=0;i<memory.memoryTypeCount;++i)if((bits&(1u<<i))&&(memory.memoryTypes[i].propertyFlags&flags)==flags)return i;
        throw std::runtime_error("No compatible avatar memory type");
    }
    void destroy_buffer(Buffer& b) {
        if(b.mapped)V(vkUnmapMemory)(device,b.memory);
        if(b.handle)V(vkDestroyBuffer)(device,b.handle,nullptr);
        if(b.memory)V(vkFreeMemory)(device,b.memory,nullptr);
        b={};
    }
    void create_buffer(Buffer& b,VkDeviceSize size,VkBufferUsageFlags usage) {
        VkBufferCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;info.size=size;info.usage=usage;
        check(V(vkCreateBuffer)(device,&info,nullptr,&b.handle),"avatar buffer");
        VkMemoryRequirements req{};V(vkGetBufferMemoryRequirements)(device,b.handle,&req);
        VkMemoryAllocateInfo allocation{};allocation.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;allocation.allocationSize=req.size;
        allocation.memoryTypeIndex=memory_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        check(V(vkAllocateMemory)(device,&allocation,nullptr,&b.memory),"avatar buffer memory");
        check(V(vkBindBufferMemory)(device,b.handle,b.memory,0),"avatar buffer bind");
        check(V(vkMapMemory)(device,b.memory,0,size,0,&b.mapped),"avatar buffer map");b.size=size;
    }
    void destroy_image(Image& image) {
        if(image.view)V(vkDestroyImageView)(device,image.view,nullptr);
        if(image.handle)V(vkDestroyImage)(device,image.handle,nullptr);
        if(image.memory)V(vkFreeMemory)(device,image.memory,nullptr);
        image={};
    }
    void create_image(Image& image,uint32_t width,uint32_t height,VkFormat format,VkImageUsageFlags usage,VkImageAspectFlags aspect) {
        VkImageCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;info.imageType=VK_IMAGE_TYPE_2D;info.format=format;
        info.extent={width,height,1};info.mipLevels=1;info.arrayLayers=1;info.samples=VK_SAMPLE_COUNT_1_BIT;info.tiling=VK_IMAGE_TILING_OPTIMAL;info.usage=usage;
        check(V(vkCreateImage)(device,&info,nullptr,&image.handle),"avatar image");
        VkMemoryRequirements req{};V(vkGetImageMemoryRequirements)(device,image.handle,&req);
        VkMemoryAllocateInfo allocation{};allocation.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;allocation.allocationSize=req.size;
        allocation.memoryTypeIndex=memory_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(V(vkAllocateMemory)(device,&allocation,nullptr,&image.memory),"avatar image memory");
        check(V(vkBindImageMemory)(device,image.handle,image.memory,0),"avatar image bind");
        image.view=create_view(image.handle,format,aspect);
    }
    VkImageView create_view(VkImage image,VkFormat format,VkImageAspectFlags aspect) {
        VkImageViewCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;info.image=image;info.viewType=VK_IMAGE_VIEW_TYPE_2D;info.format=format;
        info.subresourceRange={aspect,0,1,0,1};VkImageView view{};check(V(vkCreateImageView)(device,&info,nullptr,&view),"avatar image view");return view;
    }
    void begin_command() {
        check(V(vkResetCommandPool)(device,command_pool,0),"avatar command reset");
        VkCommandBufferBeginInfo begin{};begin.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(V(vkBeginCommandBuffer)(command,&begin),"avatar command begin");
    }
    void submit_wait(uint32_t wait_count=0,const VkSemaphore* waits=nullptr,bool* consumed=nullptr) {
        check(V(vkEndCommandBuffer)(command),"avatar command end");
        std::vector<VkPipelineStageFlags> stages(wait_count,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        VkSubmitInfo submit{};submit.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;submit.commandBufferCount=1;submit.pCommandBuffers=&command;
        submit.waitSemaphoreCount=wait_count;submit.pWaitSemaphores=waits;submit.pWaitDstStageMask=stages.data();
        check(V(vkQueueSubmit)(queue,1,&submit,VK_NULL_HANDLE),"avatar queue submit");
        if(consumed)*consumed=true;
        check(V(vkQueueWaitIdle)(queue),"avatar queue wait");
    }
    void image_barrier(VkImage image,VkImageLayout old_layout,VkImageLayout new_layout,VkAccessFlags src,VkAccessFlags dst,VkImageAspectFlags aspect) {
        VkImageMemoryBarrier b{};b.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;b.srcAccessMask=src;b.dstAccessMask=dst;
        b.oldLayout=old_layout;b.newLayout=new_layout;b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.image=image;b.subresourceRange={aspect,0,1,0,1};
        V(vkCmdPipelineBarrier)(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,&b);
    }
    void upload_texture(Image& destination,const vrm::Image& source) {
        create_image(destination,source.width,source.height,VK_FORMAT_R8G8B8A8_SRGB,VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,VK_IMAGE_ASPECT_COLOR_BIT);
        Buffer staging;
        try {
            create_buffer(staging,source.rgba.size(),VK_BUFFER_USAGE_TRANSFER_SRC_BIT);std::memcpy(staging.mapped,source.rgba.data(),source.rgba.size());
            begin_command();image_barrier(destination.handle,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,VK_ACCESS_TRANSFER_WRITE_BIT,VK_IMAGE_ASPECT_COLOR_BIT);
            VkBufferImageCopy copy{};copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.imageExtent={static_cast<uint32_t>(source.width),static_cast<uint32_t>(source.height),1};
            V(vkCmdCopyBufferToImage)(command,staging.handle,destination.handle,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
            image_barrier(destination.handle,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,VK_IMAGE_ASPECT_COLOR_BIT);
            submit_wait();destroy_buffer(staging);
        }catch(...){V(vkQueueWaitIdle)(queue);destroy_buffer(staging);throw;}
    }
    VkSampler make_sampler(const vrm::Texture* texture, bool depth = false) {
        auto wrap=[](int value){return value==33071?VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE:value==33648?VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT:VK_SAMPLER_ADDRESS_MODE_REPEAT;};
        VkSamplerCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        info.magFilter=texture&&texture->mag_filter==9728?VK_FILTER_NEAREST:VK_FILTER_LINEAR;
        info.minFilter=texture&&(texture->min_filter==9728||texture->min_filter==9984||texture->min_filter==9986)?VK_FILTER_NEAREST:VK_FILTER_LINEAR;
        if(depth)info.minFilter=info.magFilter=VK_FILTER_NEAREST;
        info.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;info.addressModeU=texture?wrap(texture->wrap_s):VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.addressModeV=texture?wrap(texture->wrap_t):VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;info.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VkSampler sampler{};check(V(vkCreateSampler)(device,&info,nullptr,&sampler),"avatar sampler");return sampler;
    }
    void create_geometry() {
        std::vector<uint32_t> all_indices;
        for(std::size_t n=0;n<model->avatar.nodes.size();++n)if(model->avatar.nodes[n].active&&model->avatar.nodes[n].mesh>=0) {
            const auto& mesh=model->avatar.meshes[model->avatar.nodes[n].mesh];
            for(std::size_t p=0;p<mesh.primitives.size();++p) {
                const auto& primitive=mesh.primitives[p];draws.push_back({n,p,vertex_count,all_indices.size(),primitive.indices.size(),primitive.material});
                vertex_count+=primitive.vertices.size();all_indices.insert(all_indices.end(),primitive.indices.begin(),primitive.indices.end());
            }
        }
        if(!vertex_count||all_indices.empty())throw std::runtime_error("No active avatar geometry");
        create_buffer(vertices,vertex_count*sizeof(GpuVertex),VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        create_buffer(indices,all_indices.size()*4,VK_BUFFER_USAGE_INDEX_BUFFER_BIT);std::memcpy(indices.mapped,all_indices.data(),all_indices.size()*4);
        create_buffer(uniform,sizeof(FrameConstants),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    }
    void create_descriptors() {
        const std::array<VkDescriptorSetLayoutBinding,5> bindings{{
            {0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {1,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {2,VK_DESCRIPTOR_TYPE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {3,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {4,VK_DESCRIPTOR_TYPE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}}};
        VkDescriptorSetLayoutCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;info.bindingCount=static_cast<uint32_t>(bindings.size());info.pBindings=bindings.data();
        check(V(vkCreateDescriptorSetLayout)(device,&info,nullptr,&descriptor_layout),"avatar descriptor layout");
        const uint32_t count=static_cast<uint32_t>(model->avatar.materials.size()+1);
        const std::array<VkDescriptorPoolSize,3> sizes{{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,count},{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,count*2},{VK_DESCRIPTOR_TYPE_SAMPLER,count*2}}};
        VkDescriptorPoolCreateInfo pool{};pool.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;pool.maxSets=count;pool.poolSizeCount=static_cast<uint32_t>(sizes.size());pool.pPoolSizes=sizes.data();
        check(V(vkCreateDescriptorPool)(device,&pool,nullptr,&descriptor_pool),"avatar descriptor pool");
        std::vector<VkDescriptorSetLayout> layouts(count,descriptor_layout);descriptor_sets.resize(count);
        VkDescriptorSetAllocateInfo allocation{};allocation.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;allocation.descriptorPool=descriptor_pool;allocation.descriptorSetCount=count;allocation.pSetLayouts=layouts.data();
        check(V(vkAllocateDescriptorSets)(device,&allocation,descriptor_sets.data()),"avatar descriptor sets");
        samplers.resize(count);depth_sampler=make_sampler(nullptr,true);
        for(uint32_t i=0;i<count;++i) {
            const auto texture=i<model->avatar.materials.size()?model->avatar.materials[i].base_texture:-1;
            const auto* t=texture>=0?&model->avatar.textures[texture]:nullptr;samplers[i]=make_sampler(t);
            const auto image=t?textures[t->image].view:white.view;
            const VkDescriptorBufferInfo buffer{uniform.handle,0,sizeof(FrameConstants)};
            const std::array<VkDescriptorImageInfo,4> images{{{VK_NULL_HANDLE,image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},{samplers[i],VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED},
                {VK_NULL_HANDLE,scene_view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},{depth_sampler,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED}}};
            std::array<VkWriteDescriptorSet,5> writes{};
            for(uint32_t b=0;b<5;++b){auto& w=writes[b];w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;w.dstSet=descriptor_sets[i];w.dstBinding=b;w.descriptorCount=1;w.descriptorType=bindings[b].descriptorType;if(b)w.pImageInfo=&images[b-1];else w.pBufferInfo=&buffer;}
            V(vkUpdateDescriptorSets)(device,static_cast<uint32_t>(writes.size()),writes.data(),0,nullptr);
        }
        const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(MaterialConstants)};
        VkPipelineLayoutCreateInfo layout{};layout.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;layout.setLayoutCount=1;layout.pSetLayouts=&descriptor_layout;layout.pushConstantRangeCount=1;layout.pPushConstantRanges=&range;
        check(V(vkCreatePipelineLayout)(device,&layout,nullptr,&pipeline_layout),"avatar pipeline layout");
    }
    void replace_scene_depth(const SceneDepth& depth) {
        if(scene_image==depth.image&&scene_generation==depth.generation)return;
        const auto replacement=create_view(depth.image,depth.format,VK_IMAGE_ASPECT_DEPTH_BIT);
        const auto old_view=scene_view;
        scene_view=replacement;scene_image=depth.image;scene_generation=depth.generation;
        for(auto set:descriptor_sets){const VkDescriptorImageInfo image{VK_NULL_HANDLE,scene_view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};VkWriteDescriptorSet write{};write.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;write.dstSet=set;write.dstBinding=3;write.descriptorCount=1;write.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;write.pImageInfo=&image;V(vkUpdateDescriptorSets)(device,1,&write,0,nullptr);}
        if(old_view)V(vkDestroyImageView)(device,old_view,nullptr);
    }
    VkPipeline make_pipeline(bool transparent) {
        const std::array<VkPipelineShaderStageCreateInfo,2> stages{{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vertex_shader,"vs_main",nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,fragment_shader,"ps_main",nullptr}}};
        const VkVertexInputBindingDescription binding{0,sizeof(GpuVertex),VK_VERTEX_INPUT_RATE_VERTEX};
        const std::array<VkVertexInputAttributeDescription,3> attrs{{{0,0,VK_FORMAT_R32G32B32_SFLOAT,0},{1,0,VK_FORMAT_R32G32B32_SFLOAT,12},{2,0,VK_FORMAT_R32G32_SFLOAT,24}}};
        VkPipelineVertexInputStateCreateInfo input{};input.sType=VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;input.vertexBindingDescriptionCount=1;input.pVertexBindingDescriptions=&binding;input.vertexAttributeDescriptionCount=static_cast<uint32_t>(attrs.size());input.pVertexAttributeDescriptions=attrs.data();
        VkPipelineInputAssemblyStateCreateInfo assembly{};assembly.sType=VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{};viewport.sType=VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;viewport.viewportCount=1;viewport.scissorCount=1;
        VkPipelineRasterizationStateCreateInfo raster{};raster.sType=VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;raster.polygonMode=VK_POLYGON_MODE_FILL;raster.cullMode=VK_CULL_MODE_NONE;raster.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;raster.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo multisample{};multisample.sType=VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;multisample.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo depth{};depth.sType=VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;depth.depthTestEnable=VK_TRUE;depth.depthWriteEnable=transparent?VK_FALSE:VK_TRUE;depth.depthCompareOp=VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState attachment{};attachment.colorWriteMask=15;attachment.blendEnable=transparent?VK_TRUE:VK_FALSE;attachment.srcColorBlendFactor=VK_BLEND_FACTOR_SRC_ALPHA;attachment.dstColorBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;attachment.colorBlendOp=VK_BLEND_OP_ADD;attachment.srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE;attachment.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;attachment.alphaBlendOp=VK_BLEND_OP_ADD;
        VkPipelineColorBlendStateCreateInfo color{};color.sType=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;color.attachmentCount=1;color.pAttachments=&attachment;
        const std::array<VkDynamicState,2> states{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};VkPipelineDynamicStateCreateInfo dynamic{};dynamic.sType=VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;dynamic.dynamicStateCount=static_cast<uint32_t>(states.size());dynamic.pDynamicStates=states.data();
        VkGraphicsPipelineCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;info.stageCount=static_cast<uint32_t>(stages.size());info.pStages=stages.data();info.pVertexInputState=&input;info.pInputAssemblyState=&assembly;info.pViewportState=&viewport;info.pRasterizationState=&raster;info.pMultisampleState=&multisample;info.pDepthStencilState=&depth;info.pColorBlendState=&color;info.pDynamicState=&dynamic;info.layout=pipeline_layout;info.renderPass=renderpass;
        VkPipeline pipeline{};check(V(vkCreateGraphicsPipelines)(device,VK_NULL_HANDLE,1,&info,nullptr,&pipeline),"avatar graphics pipeline");return pipeline;
    }
    void destroy_target() {
        for(auto framebuffer:framebuffers)V(vkDestroyFramebuffer)(device,framebuffer,nullptr);
        framebuffers.clear();
        for(auto view:swapchain_views)V(vkDestroyImageView)(device,view,nullptr);
        swapchain_views.clear();
        if(opaque)V(vkDestroyPipeline)(device,opaque,nullptr);
        opaque={};
        if(blend)V(vkDestroyPipeline)(device,blend,nullptr);
        blend={};
        if(renderpass)V(vkDestroyRenderPass)(device,renderpass,nullptr);
        renderpass={};
        destroy_image(self_depth);
        current_swapchain={};
        current_swapchain_generation=0;
    }
    void create_target(const SwapchainState& swapchain) {
        destroy_target();extent=swapchain.extent;current_format=swapchain.format;
        create_image(self_depth,extent.width,extent.height,VK_FORMAT_D32_SFLOAT,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,VK_IMAGE_ASPECT_DEPTH_BIT);
        std::array<VkAttachmentDescription,2> attachments{};attachments[0].format=swapchain.format;attachments[0].samples=VK_SAMPLE_COUNT_1_BIT;attachments[0].loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;attachments[0].storeOp=VK_ATTACHMENT_STORE_OP_STORE;attachments[0].stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;attachments[0].stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;attachments[0].initialLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;attachments[0].finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachments[1].format=VK_FORMAT_D32_SFLOAT;attachments[1].samples=VK_SAMPLE_COUNT_1_BIT;attachments[1].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;attachments[1].storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;attachments[1].stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;attachments[1].stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;attachments[1].initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;attachments[1].finalLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        const VkAttachmentReference color{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},depth{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};subpass.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;subpass.colorAttachmentCount=1;subpass.pColorAttachments=&color;subpass.pDepthStencilAttachment=&depth;
        VkRenderPassCreateInfo pass{};pass.sType=VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;pass.attachmentCount=static_cast<uint32_t>(attachments.size());pass.pAttachments=attachments.data();pass.subpassCount=1;pass.pSubpasses=&subpass;
        check(V(vkCreateRenderPass)(device,&pass,nullptr,&renderpass),"avatar render pass");
        for(auto image:swapchain.images) {
            const auto view=create_view(image,swapchain.format,VK_IMAGE_ASPECT_COLOR_BIT);swapchain_views.push_back(view);
            const std::array<VkImageView,2> views{view,self_depth.view};VkFramebufferCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;info.renderPass=renderpass;info.attachmentCount=static_cast<uint32_t>(views.size());info.pAttachments=views.data();info.width=extent.width;info.height=extent.height;info.layers=1;
            VkFramebuffer framebuffer{};check(V(vkCreateFramebuffer)(device,&info,nullptr,&framebuffer),"avatar framebuffer");framebuffers.push_back(framebuffer);
        }
        opaque=make_pipeline(false);blend=make_pipeline(true);current_swapchain=swapchain.swapchain;current_swapchain_generation=swapchain.generation;
    }
    void initialize(VkQueue selected_queue,uint32_t selected_family,const SceneDepth& depth,const SwapchainState& swapchain) {
        queue=selected_queue;family=selected_family;
        VkCommandPoolCreateInfo pool{};pool.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;pool.queueFamilyIndex=family;pool.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        check(V(vkCreateCommandPool)(device,&pool,nullptr,&command_pool),"avatar command pool");
        VkCommandBufferAllocateInfo allocation{};allocation.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;allocation.commandPool=command_pool;allocation.commandBufferCount=1;allocation.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        check(V(vkAllocateCommandBuffers)(device,&allocation,&command),"avatar command buffer");
        if(set_loader)check(set_loader(device,command),"avatar loader data");
        create_geometry();textures.resize(model->avatar.images.size());
        std::set<int> used_images;for(const auto& material:model->avatar.materials)if(material.base_texture>=0)used_images.insert(model->avatar.textures[material.base_texture].image);
        for(int image:used_images)upload_texture(textures[image],model->avatar.images[image]);
        const vrm::Image white_pixels{1,1,{255,255,255,255}};upload_texture(white,white_pixels);
        scene_view=create_view(depth.image,depth.format,VK_IMAGE_ASPECT_DEPTH_BIT);scene_image=depth.image;scene_generation=depth.generation;create_descriptors();
        auto make_shader=[&](const char* name,VkShaderModule& shader){const auto code=shader_file(shader_directory/name);VkShaderModuleCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;info.codeSize=code.size()*4;info.pCode=code.data();check(V(vkCreateShaderModule)(device,&info,nullptr,&shader),"avatar shader module");};
        make_shader("avatar.vert.spv",vertex_shader);make_shader("avatar.frag.spv",fragment_shader);
        create_target(swapchain);initialized=true;log_event("avatar.gpu-ready vertices="+std::to_string(vertex_count)+" draws="+std::to_string(draws.size()));
    }
    void skin_vertices(const vrm::RetargetResult& pose,const vrm::Matrix& actor) {
        auto* output=static_cast<GpuVertex*>(vertices.mapped);
        for(const auto& draw:draws) {
            const auto& node=model->avatar.nodes[draw.node];const auto& primitive=model->avatar.meshes[node.mesh].primitives[draw.primitive];
            const vrm::SkinPalette* palette=nullptr;if(primitive.skinned)for(const auto& candidate:pose.palettes)if(candidate.mesh_node==static_cast<int>(draw.node)){palette=&candidate;break;}
            if(primitive.skinned&&!palette)throw std::runtime_error("Missing avatar skin palette");
            for(std::size_t i=0;i<primitive.vertices.size();++i) {
                const auto& vertex=primitive.vertices[i];std::array<float,3> p{},normal{};
                if(palette)for(int influence=0;influence<4;++influence) {
                    const auto& matrix=palette->matrices.at(vertex.joints[influence]);const auto sp=transform(matrix,vertex.position,1),sn=transform(matrix,vertex.normal,0);
                    for(int c=0;c<3;++c){p[c]+=sp[c]*vertex.weights[influence];normal[c]+=sn[c]*vertex.weights[influence];}
                }else{p=vertex.position;normal=vertex.normal;}
                p=transform(pose.node_world[draw.node],p,1);normal=transform(actor,transform(pose.node_world[draw.node],normal,0),0);
                float length=std::sqrt(normal[0]*normal[0]+normal[1]*normal[1]+normal[2]*normal[2]);if(!std::isfinite(length)||length<1e-10f)throw std::runtime_error("Invalid avatar skinned normal");
                auto& v=output[draw.first_vertex+i];for(int c=0;c<3;++c){if(!std::isfinite(p[c]))throw std::runtime_error("Invalid avatar skinned position");v.position[c]=p[c];v.normal[c]=normal[c]/length;}std::copy(vertex.uv.begin(),vertex.uv.end(),v.uv);
            }
        }
    }
    void render(const VkPresentInfoKHR& present,const SwapchainState& swapchain,const SceneDepth& depth,const PlayerFrame& frame,const vrm::RetargetResult& pose,bool& consumed) {
        auto actor=frame.actor_world;
        const auto source_height=frame.source_pose.rest.at("head")[13];
        const auto avatar_height=model->avatar.nodes[model->avatar.humanoid.at("head")].world[13];
        const auto scale=source_height/avatar_height;if(!std::isfinite(scale)||scale<0.1f||scale>10)throw std::runtime_error("Unsupported avatar height");
        const auto basis=native_avatar_basis(model->avatar.version);
        actor=product(actor,basis);for(int c=0;c<3;++c)for(int r=0;r<3;++r)actor[c*4+r]*=scale;actor[12]+=debug_offset;
        skin_vertices(pose,actor);
        const auto mvp=product(frame.camera_stable_world_to_clip,actor);FrameConstants constants{};
        for(int row=0;row<4;++row)for(int col=0;col<4;++col)constants.rows[row*4+col]=mvp[col*4+row];
        constants.screen[0]=1.0f/extent.width;constants.screen[1]=1.0f/extent.height;
        constants.screen[2]=frame.camera_jitter_uv[0];constants.screen[3]=frame.camera_jitter_uv[1];
        std::memcpy(uniform.mapped,&constants,sizeof constants);
        begin_command();
        image_barrier(depth.image,depth.layout,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,VK_IMAGE_ASPECT_DEPTH_BIT);
        const auto image_index=present.pImageIndices[0];
        image_barrier(swapchain.images.at(image_index),VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_IMAGE_ASPECT_COLOR_BIT);
        std::array<VkClearValue,2> clears{};clears[1].depthStencil.depth=0;
        VkRenderPassBeginInfo begin{};begin.sType=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;begin.renderPass=renderpass;begin.framebuffer=framebuffers.at(image_index);begin.renderArea={{0,0},extent};begin.clearValueCount=static_cast<uint32_t>(clears.size());begin.pClearValues=clears.data();
        V(vkCmdBeginRenderPass)(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport viewport{0,0,static_cast<float>(extent.width),static_cast<float>(extent.height),0,1};const VkRect2D scissor{{0,0},extent};
        V(vkCmdSetViewport)(command,0,1,&viewport);V(vkCmdSetScissor)(command,0,1,&scissor);
        const VkDeviceSize offset=0;V(vkCmdBindVertexBuffers)(command,0,1,&vertices.handle,&offset);V(vkCmdBindIndexBuffer)(command,indices.handle,0,VK_INDEX_TYPE_UINT32);
        for(int pass=0;pass<2;++pass) {
            V(vkCmdBindPipeline)(command,VK_PIPELINE_BIND_POINT_GRAPHICS,pass?blend:opaque);
            for(const auto& draw:draws) {
                const vrm::Material fallback{};const auto& material=draw.material>=0?model->avatar.materials[draw.material]:fallback;
                const bool transparent=material.alpha==vrm::AlphaMode::Blend;if(transparent!=(pass==1))continue;
                const auto set=descriptor_sets[draw.material>=0?static_cast<std::size_t>(draw.material):model->avatar.materials.size()];
                V(vkCmdBindDescriptorSets)(command,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline_layout,0,1,&set,0,nullptr);
                MaterialConstants parameters{};std::copy(material.base_color.begin(),material.base_color.end(),parameters.color);parameters.cutoff=material.alpha_cutoff;
                parameters.alpha=material.alpha==vrm::AlphaMode::Mask?1:transparent?2:0;parameters.unlit=material.unlit?1:0;
                parameters.gamma=current_format==VK_FORMAT_R8G8B8A8_SRGB||current_format==VK_FORMAT_B8G8R8A8_SRGB?0:1;
                V(vkCmdPushConstants)(command,pipeline_layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof parameters,&parameters);
                V(vkCmdDrawIndexed)(command,static_cast<uint32_t>(draw.index_count),1,static_cast<uint32_t>(draw.first_index),static_cast<int32_t>(draw.first_vertex),0);
            }
        }
        V(vkCmdEndRenderPass)(command);
        image_barrier(swapchain.images.at(image_index),VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_MEMORY_READ_BIT,VK_IMAGE_ASPECT_COLOR_BIT);
        if(depth.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)image_barrier(depth.image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,depth.layout,VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_MEMORY_READ_BIT,VK_IMAGE_ASPECT_DEPTH_BIT);
        submit_wait(present.waitSemaphoreCount,present.pWaitSemaphores,&consumed);
    }
    ~Impl() {
        if(!device)return;
        destroy_target();
        if(vertex_shader)V(vkDestroyShaderModule)(device,vertex_shader,nullptr);
        if(fragment_shader)V(vkDestroyShaderModule)(device,fragment_shader,nullptr);
        if(descriptor_pool)V(vkDestroyDescriptorPool)(device,descriptor_pool,nullptr);
        if(pipeline_layout)V(vkDestroyPipelineLayout)(device,pipeline_layout,nullptr);
        if(descriptor_layout)V(vkDestroyDescriptorSetLayout)(device,descriptor_layout,nullptr);
        for(auto sampler:samplers)if(sampler)V(vkDestroySampler)(device,sampler,nullptr);
        if(depth_sampler)V(vkDestroySampler)(device,depth_sampler,nullptr);
        if(scene_view)V(vkDestroyImageView)(device,scene_view,nullptr);
        for(auto& image:textures)destroy_image(image);
        destroy_image(white);
        destroy_buffer(vertices);
        destroy_buffer(indices);
        destroy_buffer(uniform);
        if(command_pool)V(vkDestroyCommandPool)(device,command_pool,nullptr);
    }
#undef V
};
AvatarRenderer::AvatarRenderer(VkInstance instance,VkPhysicalDevice physical,VkDevice device,PFN_vkGetInstanceProcAddr gipa,PFN_vkGetDeviceProcAddr gdpa,PFN_vkSetDeviceLoaderData set_loader):impl(std::make_unique<Impl>()) {
    const auto& startup=runtime_startup_context();
    if(!startup.ready()||!startup.bridge)return;
    impl->device=device;impl->gdpa=gdpa;impl->set_loader=set_loader;
    const auto get_memory=reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance,"vkGetPhysicalDeviceMemoryProperties"));get_memory(physical,&impl->memory);
    const auto get_queues=reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(instance,"vkGetPhysicalDeviceQueueFamilyProperties"));
    uint32_t queue_count=0;get_queues(physical,&queue_count,nullptr);impl->queue_properties.resize(queue_count);get_queues(physical,&queue_count,impl->queue_properties.data());impl->queue_properties.resize(queue_count);
    impl->bridge=std::make_unique<EnshroudedBridge>(*startup.bridge);
    if(!impl->bridge->ready())throw std::runtime_error("Game pose profile: "+impl->bridge->error());
    impl->shader_directory=startup.runtime_directory/L"shaders";
    impl->native_replacement=true;
    impl->native_mode=true;
    impl->gpu_skinning=true;
    std::shared_ptr<const PreparedAvatar> initial;
    if(auto* service=avatar_runtime_service();service&&service->replacement_enabled())initial=service->active();
    if(initial)impl->model=std::make_unique<AvatarCpuModel>(initial,impl->native_replacement,impl->gpu_skinning);
    impl->active=bool(initial)||impl->native_mode;
    if(initial){log_event_lazy([&]{return "avatar.cpu-ready title="+initial->name+" vertices="+std::to_string(initial->asset->vertex_count);});
        for(const auto& warning:initial->asset->warnings)log_event("avatar.limitation "+warning);}
    if(impl->native_mode)log_event(impl->gpu_skinning?"avatar.skinning mode=gpu":"avatar.skinning mode=cpu-comparison");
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
        if(!impl->native_mode||!impl->gpu_skinning){error="Live switching requires native GPU rendering";return false;}
        if(!impl->staged||impl->staged->generation!=candidate->generation||impl->staged->model!=candidate->model){
            auto model=std::make_unique<AvatarCpuModel>(candidate->model,impl->native_replacement,true);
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
        if(!impl->native_mode||!impl->gpu_skinning||!candidate->model){error="Live switching requires a prepared native model";return false;}
        auto found=impl->players.find(candidate->subject);
        if(found==impl->players.end()){
            if(impl->players.size()>=15){error="Player rendering capacity reached";return false;}
            found=impl->players.emplace(candidate->subject,decltype(impl->players)::mapped_type{}).first;
        }
        auto& state=found->second;state.staged_publication.reset();state.staged_gpu_ready=ready;
        if(!state.staged||state.staged->generation!=candidate->generation||state.staged->model!=candidate->model){
            auto model=std::make_unique<AvatarCpuModel>(candidate->model,impl->native_replacement,true);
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
        const auto clear_local_stage=[&]{impl->staged.reset();impl->staged_model.reset();impl->staged_publication.reset();impl->staged_failure.clear();impl->staged_gpu_ready=false;};
        try{
            const auto target_for=[&](const std::string& subject){
                const AvatarSubjectSelection* found=nullptr;
                if(targets.size()>16)return found;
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
    std::uint64_t source_buffer_epoch,const std::vector<NativePlayerPoseOwner>& player_owners)noexcept {
    consumed=false;if(!enabled()||present.swapchainCount!=1)return false;
    try {
        std::lock_guard<std::mutex> resources(impl->resource_mutex);
        const auto previous=impl->publication;
        auto* service=avatar_runtime_service();
        const auto selected_subjects=service?service->subjects():nullptr;
        std::map<std::string,const AvatarSubjectSelection*> selections;
        if(selected_subjects){if(selected_subjects->size()>16)return false;
            for(const auto& target:*selected_subjects)if(!selections.emplace(target.subject,&target).second)return false;}
        std::map<std::string,std::shared_ptr<const NativePoseOwner>> owners;
        if(player_owners.size()>16)return false;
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
            if(!state.model||state.model->prepared!=target.model)state.model=std::make_unique<AvatarCpuModel>(target.model,impl->native_replacement,impl->gpu_skinning);
        }
        impl->staged_publication.reset();
        GpuSnapshot snapshot;
        FallbackCaptureMetadata capture_facts;
        FallbackPoseDiagnostics pose_diagnostics;
        auto outcome=track_fallback_outcome([&](bool success,const char* phase){
            if(!impl->native_mode)return;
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
        if(impl->native_mode)impl->publication.reset();
        const auto capture_sequence=++impl->capture_sequence;
        uint32_t family=0;
        if(!probe.queue_family(queue,family)||family>=impl->queue_properties.size()||!(impl->queue_properties[family].queueFlags&VK_QUEUE_GRAPHICS_BIT)){impl->report("Presentation queue does not support avatar graphics");return false;}
        const auto depth=graphics.scene_depth();const auto swapchain=graphics.swapchain(present.pSwapchains[0]);
        if(!depth||swapchain.images.empty()){impl->report("Scene depth/swapchain not ready");return false;}
        if(depth.format!=VK_FORMAT_D32_SFLOAT||depth.samples!=VK_SAMPLE_COUNT_1_BIT||!(depth.usage&VK_IMAGE_USAGE_SAMPLED_BIT)||depth.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL){impl->report("Unsupported scene depth layout/format");return false;}
        const auto accessible=[&](VkSharingMode sharing,uint32_t owner,const std::vector<uint32_t>& families){return sharing==VK_SHARING_MODE_CONCURRENT?std::find(families.begin(),families.end(),family)!=families.end():owner==family;};
        if(!accessible(depth.sharing_mode,depth.owner_queue_family,depth.queue_families)){impl->report("Scene depth is owned by another queue family");return false;}
        if(!(swapchain.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)||!swapchain.extent.width||!swapchain.extent.height||
            (swapchain.format!=VK_FORMAT_R8G8B8A8_UNORM&&swapchain.format!=VK_FORMAT_R8G8B8A8_SRGB&&swapchain.format!=VK_FORMAT_B8G8R8A8_UNORM&&swapchain.format!=VK_FORMAT_B8G8R8A8_SRGB)){impl->report("Unsupported presentation image usage/format");return false;}
        const auto image_index=present.pImageIndices[0];
        if(image_index>=swapchain.images.size()||image_index>=swapchain.image_owners.size()||!accessible(swapchain.sharing_mode,swapchain.image_owners[image_index],swapchain.queue_families)){impl->report("Presentation image is owned by another queue family");return false;}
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
                auto value=hold_native_contact_publication(leaf,source_buffer_epoch,GetTickCount64(),cohort_serial,raw,owner,
                    [&](const vrm::Avatar&asset,const vrm::RetargetResult&baseline){return std::make_shared<NativeAvatarPose>(make_native_avatar_pose(asset,baseline,nullptr,
                        make_native_surface_selection(asset,leaf->appearance.get()).needs_vertices()));});
                if(!value)continue;
                auto result=std::make_shared<NativeAvatarPublication>(*value);result->presentation_serial=capture_sequence;
                apply_native_mouth_weights(*result,result->subject.empty()?impl->current_mouth:MouthSnapshot{},impl->mouth_strength,impl->gpu_skinning);
                if(service)result->appearance=service->appearance_for(model->prepared);
                if(!group)group=std::move(result);else group->additional_subjects.push_back(std::move(result));
            }
            if(group)++pose_diagnostics.retained_views;
            return group;
        };
        if(impl->native_mode&&source_buffer_epoch&&!capture_anchor) {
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
        if(impl->native_mode){
            outcome.phase="view-budget";
            if(snapshot.additional_views.size()>3)throw std::runtime_error("Native view budget exceeded");
            auto children=std::move(snapshot.additional_views);snapshot.additional_views.clear();
            std::vector<GpuSnapshot> views;views.push_back(std::move(snapshot));
            for(auto& child:children){if(!child.additional_views.empty())throw std::runtime_error("Nested native views");views.push_back(std::move(child));}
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
                    outcome.phase="view-pose";
                    const auto cohort_serial=++impl->frame_count;
                    std::shared_ptr<NativeAvatarPublication> group;
                    const auto append=[&](std::shared_ptr<NativeAvatarPublication> publication){
                        if(!group)group=std::move(publication);else group->additional_subjects.push_back(std::move(publication));
                    };
                    const auto appearance=[&](AvatarCpuModel& model){return service?service->appearance_for(model.prepared):std::shared_ptr<const AvatarAppearance>{};};
                    if(impl->model&&target_enabled(""))try{append(impl->model->build_native_view(impl->pose_observer(),view,cohort_serial,capture_sequence,
                        *impl->bridge,impl->current_mouth,impl->mouth_strength,impl->debug_offset,impl->timings,&impl->player_trace,nullptr,owner_for(""),&failure_detail,
                        "",identity_for(""),generation_for(""),appearance(*impl->model)));
                    }catch(const std::exception& error){pose_diagnostics.record(capture_facts,outcome.phase,error.what(),failure_detail.c_str());impl->report("View pose: "+std::string(error.what()));}
                    for(auto& item:impl->players){auto& state=item.second;
                        if(!state.model||!target_enabled(item.first)||!owner_for(item.first))continue;
                        try{append(state.model->build_native_view(impl->pose_observer(),view,cohort_serial,capture_sequence,
                            *impl->bridge,MouthSnapshot{},impl->mouth_strength,impl->debug_offset,impl->timings,nullptr,nullptr,owner_for(item.first),nullptr,
                            item.first,identity_for(item.first),generation_for(item.first),appearance(*state.model)));
                        }catch(const std::exception&){/* An off-screen/unavailable subject stays native. */}
                    }
                    if(group&&!native_publication_subjects_valid(group))group.reset();
                    if(group){if(!root)root=std::move(group);else root->additional_views.push_back(std::move(group));}
                    if(impl->staged_gpu_ready&&impl->staged_model&&target_enabled("")){
                        std::string staged_detail;
                        try{auto candidate=impl->staged_model->build_native_view(impl->pose_observer(),view,cohort_serial,capture_sequence,
                            *impl->bridge,impl->current_mouth,impl->mouth_strength,impl->debug_offset,impl->timings,nullptr,&candidate_source_valid,owner_for(""),&staged_detail,
                            "",identity_for(""),impl->staged?impl->staged->generation:0,appearance(*impl->staged_model));
                            observe_avatar_loading(impl->staged?impl->staged->generation:0,AvatarLoadStage::Pose,"ready");
                            if(!staged_root)staged_root=std::move(candidate);else staged_root->additional_views.push_back(std::move(candidate));
                        }catch(const std::exception& error){observe_avatar_loading(impl->staged?impl->staged->generation:0,AvatarLoadStage::PoseError,"pose-rejected",error.what(),candidate_source_valid,staged_detail);if(candidate_source_valid)impl->staged_failure=std::string("Model cannot use the current game pose: ")+error.what();}
                    }
                    for(auto& item:impl->players){auto& state=item.second;
                        if(!state.staged_gpu_ready||!state.staged_model||!state.staged||!target_enabled(item.first)||!owner_for(item.first))continue;
                        bool source_valid=false;
                        try{auto candidate=state.staged_model->build_native_view(impl->pose_observer(),view,cohort_serial,capture_sequence,
                            *impl->bridge,MouthSnapshot{},impl->mouth_strength,impl->debug_offset,impl->timings,nullptr,&source_valid,owner_for(item.first),nullptr,
                            item.first,identity_for(item.first),state.staged->generation,appearance(*state.staged_model));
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
        }
        if(!impl->model)return false;
        const auto frame=impl->bridge->read_player_frame(snapshot);if(!frame){impl->report(frame.error);return false;}
        if(debug_report_sources_pending())debug_report_observe_player(frame,snapshot.captured_milliseconds);
        const auto identified=std::chrono::steady_clock::now();
        if(!impl->native_mode) {
            if(!impl->initialized)impl->initialize(queue,snapshot.queue_family,depth,swapchain);
            if(impl->queue!=queue||impl->family!=snapshot.queue_family)throw std::runtime_error("Graphics queue changed");
            if(impl->current_swapchain!=swapchain.swapchain||impl->current_swapchain_generation!=swapchain.generation)impl->create_target(swapchain);
            impl->replace_scene_depth(depth);
        }
        vrm::RetargetOptions options;options.align_rest_directions=true;
        options.source_to_avatar_basis=native_avatar_basis(impl->model->avatar.version);
        options.source_rest_height=frame.source_pose.rest.at("head")[13];options.avatar_rest_height=impl->model->avatar.nodes[impl->model->avatar.humanoid.at("head")].world[13];
        auto pose=impl->model->retarget_pose(frame.source_pose,options);if(!pose){impl->report("Retarget: "+pose.error);return false;}
        impl->model->apply_springs(pose,frame,snapshot.captured_milliseconds,snapshot.source_epoch,options.source_rest_height/options.avatar_rest_height);
        const auto posed=std::chrono::steady_clock::now();

        auto rendering_present=present;
        if(consumed){rendering_present.waitSemaphoreCount=0;rendering_present.pWaitSemaphores=nullptr;}
        impl->render(rendering_present,swapchain,depth,frame,pose,consumed);
        const auto finished=std::chrono::steady_clock::now();
        const auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
        const std::array<double,5> elapsed{ms(started,finished),ms(started,copied),ms(copied,identified),ms(identified,posed),ms(posed,finished)};
        for(std::size_t i=0;i<elapsed.size();++i)impl->timings[i]+=elapsed[i];
        ++impl->frame_count;if(impl->frame_count==1||impl->frame_count%300==0)log_event("avatar.frame-rendered count="+std::to_string(impl->frame_count)+" source-joints="+std::to_string(frame.observed_joint_count)+" parts="+std::to_string(frame.parts.size()));
        impl->player_trace.sample(impl->frame_count,frame,pose,impl->model->avatar);
        if(impl->frame_count%300==0){std::string detail="avatar.timing-ms total,readback,identify,retarget,render=";for(auto value:impl->timings)detail+=std::to_string(value/300)+",";log_event(detail);impl->timings={};}
        impl->last_error.clear();return true;
        }catch(const std::exception& error){pose_diagnostics.record(capture_facts,outcome.phase,error.what());impl->report(error.what());impl->active=false;return false;}
        catch(...){pose_diagnostics.record(capture_facts,outcome.phase,"Unknown renderer failure");impl->report("Unknown renderer failure");impl->active=false;return false;}
    }catch(const std::exception& error){impl->report(error.what());impl->active=false;return false;}catch(...){impl->report("Unknown renderer failure");impl->active=false;return false;}
}
ModMouthSupport AvatarRenderer::mouth_support()const noexcept {
    try{std::lock_guard<std::mutex> guard(impl->resource_mutex);
        if(!impl->active||!impl->model||!impl->model->avatar.vertex_count)return ModMouthSupport::NoAvatar;
        if(!impl->native_mode||!impl->gpu_skinning)return ModMouthSupport::Unavailable;
        if(!impl->model->avatar.mouth)return ModMouthSupport::NoShapes;
        if(impl->model->native_skin_asset&&!impl->model->native_skin_asset->mouth)return ModMouthSupport::Unavailable;
        return impl->model->avatar.mouth->available==31?ModMouthSupport::Ready:ModMouthSupport::Partial;
    }catch(...){return ModMouthSupport::Unavailable;}
}
void AvatarRenderer::native_image_destroyed(VkImage image) noexcept {
    try {
        std::lock_guard<std::mutex> resources(impl->resource_mutex);
        if(impl->scene_image!=image)return;
        if(impl->scene_view)impl->function<PFN_vkDestroyImageView>("vkDestroyImageView")(impl->device,impl->scene_view,nullptr);
        impl->scene_view={};impl->scene_image={};impl->scene_generation=0;
    }catch(...){log_event("avatar.image-retirement.failed");}
}
void AvatarRenderer::native_swapchain_destroyed(VkSwapchainKHR swapchain) noexcept {
    try {
        std::lock_guard<std::mutex> resources(impl->resource_mutex);
        if(impl->current_swapchain==swapchain)impl->destroy_target();
    }catch(...){log_event("avatar.swapchain-retirement.failed");}
}
}
