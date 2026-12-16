#pragma once
#include "avatar_player_types.hpp"
#include "remote_voice_observer.hpp"
#include <optional>

namespace evrm::remote_voice {
// One immutable view of the remote mouths for all fresh, staged and held
// publications in this presentation. The returned copy outlives the lock.
class RenderFrame {
public:
    template<class Source>
    std::optional<RenderFrame> update(Source* worker,const std::vector<AvatarSubjectSelection>* targets)noexcept {
        if(!worker)return std::nullopt;
        const auto session=worker->session.load();
        if(!(session&1))return std::nullopt;
        // Different queues may present concurrently. Serialize the viewer
        // history and process-wide mask, never the pose work that follows.
        std::lock_guard<std::mutex> guard(worker->present_mutex);
        if(session!=worker->session.load())return std::nullopt;
        worker->note_present();
        if(session_!=session){viewers_={};session_=session;}
        const auto now=worker->now_us();
        std::uint16_t mask=0,seen=0;
        if(targets&&targets->size()<=slots)for(const auto& target:*targets){
            const auto& id=target.identity;
            if(target.subject.empty()||id.local||!id.account||!target.replacement_enabled||!target.model)continue;
            const unsigned slot=id.connection&connection_mask;
            if(slot>=slots)continue;
            const auto bit=std::uint16_t(1u<<slot);
            // Ambiguous slot mappings must animate neither avatar.
            if(seen&bit){mask&=~bit;continue;}
            seen|=bit;
            mask|=bit;
            if(accounts_[slot]!=id.account)viewers_[slot]={};
            accounts_[slot]=id.account;
            viewers_[slot].observe(id.connection,now);
        }
        worker->mixer.set_mask(mask,session);
        for(unsigned i=0;i<slots;++i){
            if(mask&(1u<<i))mouths_[i]=worker->mixer.snapshot(viewers_[i],now);
            else {viewers_[i]={};accounts_[i]=0;}
        }
        if(session!=worker->session.load())return std::nullopt;
        return *this;
    }
    MouthSnapshot lookup(const NativePlayerIdentity& id)const noexcept {
        const unsigned i=id.connection&connection_mask;
        if(i>=slots||id.local||!id.account||accounts_[i]!=id.account||viewers_[i].connection!=id.connection)return {};
        return mouths_[i];
    }
private:
    std::uint64_t session_=0;
    std::array<std::uint64_t,slots> accounts_{};
    std::array<Viewer,slots> viewers_{};
    std::array<MouthSnapshot,slots> mouths_{};
};
}
