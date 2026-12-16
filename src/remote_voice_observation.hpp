#pragma once
#include "remote_voice_worker.hpp"
#include "local_voice_observation.hpp"
#include <string>

namespace evrm::remote_voice {
struct OpusSpan {const std::uint8_t* data;std::uint64_t size;};
static_assert(sizeof(OpusSpan)==16);
using Receive=void(*)(void*,const OpusSpan*);
using Decode=std::int64_t(*)(void*,VoiceFloatSpan*,const OpusSpan*);

// The scheduler and the emitted row use the same snapshot, even if a hook
// changes a flag while the worker is formatting the counters.
struct ReportState {
    unsigned active_slots=0;
    bool receive=false,decode=false,present=false,off_present=false;
};
struct ReportCadence {
    std::uint64_t session=0,start=0,next=0;
    ReportState last;
    bool due(std::uint64_t enabled_session,std::uint64_t now,ReportState state)noexcept;
};

struct Observation {
    std::atomic<std::uint64_t> packets{0},records{0},concealed{0},other_results{0},missing{0};
    std::atomic<std::uint64_t> copies{0},queued{0},signals{0},slot_count{0};
    std::atomic<std::uint64_t> last_packet_records{0},inspection_us{0};
    struct HookThreads {
        std::atomic<unsigned> first{0};
        std::atomic<bool> second_thread_seen{false};
        void note()noexcept;
    } receive_threads,decode_threads,present_threads;
    std::atomic<unsigned> latest_present{0};
    std::atomic<bool> receive_off_present{false};
    std::atomic<std::uint64_t> out_of_range{0};
    std::array<std::atomic<std::uint64_t>,5> gaps{};
    void present()noexcept;
    void arrival(unsigned slot,std::uint64_t now)noexcept;
    std::atomic<std::uint64_t> max_records{0};
    void report(const Mixer&,ReportState state,std::string& previous)const noexcept;
    std::array<std::atomic<std::uint64_t>,slots> last_arrival{},gap_us{};
    Receive receive_original=nullptr;
    Decode decode_original=nullptr;
    std::uintptr_t receive_return=0,decode_return=0;
    void packet(Worker&,std::uintptr_t caller,void*,const OpusSpan*)noexcept;
    std::int64_t decoded(Worker&,std::uintptr_t caller,void*,VoiceFloatSpan*,const OpusSpan*)noexcept;
};
}
