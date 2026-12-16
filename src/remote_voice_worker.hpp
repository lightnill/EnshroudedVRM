#pragma once
#include "remote_voice_contract.hpp"
#include "voice_analyser.hpp"
#include "voice_clock.hpp"
#include <memory>
#include <mutex>
#include <thread>

namespace evrm::remote_voice {
inline constexpr unsigned slots=16;
struct Limits {
    // Provisional until the two-client T11 burst distribution is known.
    unsigned contexts=8, depth=12, blocks_per_turn=16, budget_us=4000, max_age_us=90000;
};
struct Record {
    VoicePcmBlock pcm;
    std::uintptr_t decoder_key=0;
    std::uint32_t stream_key=0;
};
class Queue {
public:
    static constexpr unsigned capacity=16;
    bool push(Record&,unsigned depth)noexcept;
    bool pop(Record&)noexcept;
    bool empty()const noexcept;
    std::atomic<std::uint64_t> dropped{0};
private:
    // 0 = free, UINT64_MAX = exclusively claimed, otherwise publication order.
    // Only the owner reads or writes the non-atomic payload.
    struct Cell {std::atomic<std::uint64_t> order{0};Record record;};
    std::array<Cell,capacity> cells_;
    std::atomic_flag producer_=ATOMIC_FLAG_INIT;
    std::uint64_t sequence_=0;
    std::atomic<std::uint64_t> published_{0};
};
struct Viewer {
    std::uint32_t connection=0;
    std::uint64_t first_seen_us=0;
    void observe(std::uint32_t current,std::uint64_t now)noexcept {
        if(!first_seen_us||current!=connection){connection=current;first_seen_us=now;}
    }
};
MouthSnapshot visible(MouthSnapshot,std::uint64_t first_seen,std::uint64_t now)noexcept;

class Mixer {
public:
    explicit Mixer(Limits limits={})noexcept;
    void configure(VoiceAnalysisTuning tuning)noexcept;
    // Presenters publish under the worker mutex. A settings change invalidates
    // the publication by session without ever writing the renderer's mask.
    std::atomic<std::uint64_t> session{1};
    void set_mask(std::uint16_t mask,std::uint64_t for_session)noexcept;
    void set_mask(std::uint16_t mask)noexcept{set_mask(mask,session.load());}
    std::uint16_t mask()const noexcept{
        const auto current=session.load();
        return (current&1)&&published_session_.load()==current?mask_.load(std::memory_order_acquire):0;
    }
    std::uint64_t token(unsigned slot)const noexcept;
    bool submit(unsigned slot,Record& block)noexcept;
    MouthSnapshot snapshot(const Viewer&,std::uint64_t now)const noexcept;
    // Only the analysis thread may iterate or access the analyser objects.
    unsigned iterate(std::uint64_t now)noexcept;
    bool empty()const noexcept;
    std::uint64_t drops()const noexcept;
    std::atomic<unsigned> allocated{0};
    std::atomic<bool> contexts_unavailable{false};
    std::uint64_t creation_deferrals=0,max_creation_us=0; // analysis thread only
    struct Statistics {
        std::atomic<std::uint64_t> processed{0},resets{0},discarded{0};
    };
    const Statistics& stats(unsigned i)const noexcept{return speakers_[i].stats;}
private:
    friend struct MixerTestAccess;
    struct Speaker {
        Queue queue;
        MouthSnapshotExchange mouth;
        std::atomic<std::uint64_t> generation{1};
        Statistics stats;
        std::unique_ptr<VoiceVowelAnalyser> analyser;
        std::uint64_t last=0,stamp=0,epoch=0,sequence=0,deferred_after=0;
        std::uintptr_t decoder_key=0;
        std::uint32_t stream_key=0;
        void pause()noexcept;
    };
    bool retire_failed(Speaker&)noexcept;
    bool acquire(Speaker&)noexcept;
    std::uint64_t creation_started_us_=0,creation_finished_us_=0;
    bool defer_creation(Speaker&)noexcept;
    bool sdk_reported_=false;
    void consume(unsigned slot,Record&,std::uint64_t now)noexcept;
    Limits limits_;
    std::atomic<std::uint64_t> published_session_{0};
    std::atomic<std::uint16_t> mask_{0};
    std::atomic<std::uint64_t> tuning_{0};
    std::array<Speaker,slots> speakers_;
    unsigned cursor_=0;
    VoiceClock clock_;
};

struct Observation;
class Worker {
public:
    explicit Worker(Observation* observation=nullptr)noexcept;
    ~Worker();
    bool ready()const noexcept{return thread_.joinable();}
    void enable(bool enabled,VoiceAnalysisTuning tuning)noexcept;
    void signal()noexcept;
    std::uint64_t now_us()const noexcept{return clock_.now_us();}
    bool parked()const noexcept{return parked_.load(std::memory_order_acquire);}
    Mixer mixer;
    std::atomic<std::uint64_t>& session=mixer.session;
    // Leaf lock, held only while sampling and publishing a presentation.
    std::mutex present_mutex;
    void note_present()noexcept;
    void clear_present()noexcept;
    std::atomic<bool> unexpected_count{false};
private:
    Observation* observation_;
    void run()noexcept;
    VoiceClock clock_;
    void* event_=nullptr;
    std::thread thread_;
    std::atomic<bool> stop_{false},parked_{false};
};
}
