#pragma once
#include "runtime_log.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace evrm {
enum class AvatarLoadStage:std::uint8_t {Import,Prerequisite,Upload,UploadError,Fence,Pose,PoseError,Renderer,Backend,Service,Count};
namespace loading_detail {
constexpr std::array<const char*,10> stage_names={"import","prerequisite","upload","upload-error","upload-fence","pose","pose-error","renderer-activation","backend-activation","service-activation"};
struct Observation {
    bool available=false;
    std::array<char,48> status{};
    std::array<char,256> detail{};
    std::array<char,768> context{};
    std::int64_t result=0;
    std::uint64_t first_ms=0,last_ms=0,last_logged_ms=0,count=0;
};
struct Candidate {
    std::uint64_t generation=0;
    std::array<Observation,static_cast<std::size_t>(AvatarLoadStage::Count)> stages{};
};
struct History {
    std::mutex mutex;
    std::array<Candidate,16> candidates{};
    std::size_t next=0;
};
inline History& history(){static History value;return value;}
template<std::size_t N> std::array<char,N> bounded(std::string_view value)noexcept {
    std::array<char,N> output{};
    for(std::size_t i=0;i<std::min(value.size(),N-1);++i){const auto c=static_cast<unsigned char>(value[i]);output[i]=c>=32&&c!=127?char(c):' ';}
    return output;
}
inline std::string row(std::uint64_t generation,std::size_t stage,const Observation& value){
    return "avatar-loading generation="+std::to_string(generation)+" stage="+stage_names[stage]+
        " status="+value.status.data()+" result="+std::to_string(value.result)+
        " count="+std::to_string(value.count)+" first-ms="+std::to_string(value.first_ms)+
        " last-ms="+std::to_string(value.last_ms)+" detail={"+value.detail.data()+"} context={"+value.context.data()+"}";
}
}
// Keep the state update short and reliable. Formatting and I/O happen outside it.
inline void observe_avatar_loading(std::uint64_t generation,AvatarLoadStage stage,std::string_view status,
    std::string_view detail={},std::int64_t result=0,std::string_view context={})noexcept {
    if(!generation||stage>=AvatarLoadStage::Count)return;
    try{
        auto& history=loading_detail::history();
        std::unique_lock<std::mutex> guard(history.mutex);
        auto found=std::find_if(history.candidates.begin(),history.candidates.end(),[&](const auto& value){return value.generation==generation;});
        if(found==history.candidates.end()){
            found=history.candidates.begin()+history.next;history.next=(history.next+1)%history.candidates.size();
            *found={};found->generation=generation;
        }
        const auto index=static_cast<std::size_t>(stage);
        auto& value=found->stages[index];
        const auto next_status=loading_detail::bounded<48>(status);
        const auto next_detail=loading_detail::bounded<256>(detail);
        const auto next_context=loading_detail::bounded<768>(context);
        const auto now=GetTickCount64();
        const bool first=!value.available;
        const bool changed=first||value.status!=next_status||value.detail!=next_detail||value.context!=next_context||value.result!=result;
        const auto previous_log=value.last_logged_ms;
        if(changed){value={};value.available=true;value.first_ms=now;value.status=next_status;value.detail=next_detail;value.context=next_context;value.result=result;value.last_logged_ms=previous_log;}
        value.last_ms=now;++value.count;
        const bool terminal=changed&&(status=="failed"||status=="committed");
        if(!first&&!terminal&&now>=value.last_logged_ms&&now-value.last_logged_ms<(changed?1000u:15000u))return;
        value.last_logged_ms=now;
        const auto snapshot=value;
        guard.unlock();log_event_lazy([&]{return loading_detail::row(generation,index,snapshot);});
    }catch(...){}
}
inline std::string avatar_loading_report(const std::string& version={}){
    auto& history=loading_detail::history();
    // Copy under the lock, then format away from the rendering thread.
    std::array<loading_detail::Candidate,16> candidates;
    {std::lock_guard<std::mutex> guard(history.mutex);candidates=history.candidates;}
    std::string output="EnshroudedVRM";
    if(!version.empty())output+=" "+version;
    output+=" loading history\nLatest observations per candidate and stage. Timestamps are process-host uptime in milliseconds.\n";
    for(const auto& candidate:candidates){
        if(!candidate.generation)continue;
        for(std::size_t i=0;i<candidate.stages.size();++i)if(candidate.stages[i].available)
            output+=loading_detail::row(candidate.generation,i,candidate.stages[i])+'\n';
    }
    return output;
}
}
