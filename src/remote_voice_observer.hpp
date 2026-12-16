#pragma once
#include "mod_settings.hpp"
#include "remote_voice_worker.hpp"

namespace evrm::remote_voice {
RemoteVoiceState status()noexcept;
void request(const ModSettings&)noexcept;
// M2 frame entry: one load, then skip the entire roster on nullptr.
// The worker is process-owned. Use its now_us() for Viewer::observe and
// snapshot. Publish only actively replaced remote slots via mixer.set_mask.
extern std::atomic<Worker*> active;
inline Worker* frame()noexcept {
    auto* worker=active.load(std::memory_order_relaxed);
    if(worker)std::atomic_thread_fence(std::memory_order_acquire);
    return worker;
}
}
