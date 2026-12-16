#include "remote_voice_observer.hpp"
#include "remote_voice_observation.hpp"
#include "remote_voice_pe.hpp"
#include "runtime_log.hpp"
#include "voice_setup.hpp"
#include "../vendor/minhook/include/MinHook.h"
#include <intrin.h>
#include <mutex>

namespace evrm::remote_voice {
std::atomic<Worker*> active{nullptr};
namespace {
Observation observation;
__declspec(noinline) void receive_observed(void* client,const OpusSpan* data)noexcept {
    auto* worker=active.load(std::memory_order_relaxed);
    if(!worker)return observation.receive_original(client,data);
    // Pair with active.store(release) only on the enabled branch. The
    // relaxed off path never touches the newly constructed worker.
    std::atomic_thread_fence(std::memory_order_acquire);
    observation.packet(*worker,reinterpret_cast<std::uintptr_t>(_ReturnAddress()),client,data);
}
__declspec(noinline) std::int64_t decode_observed(void* key,VoiceFloatSpan* pcm,const OpusSpan* input)noexcept {
    auto* worker=active.load(std::memory_order_relaxed);
    if(!worker)return observation.decode_original(key,pcm,input);
    std::atomic_thread_fence(std::memory_order_acquire);
    return observation.decoded(*worker,reinterpret_cast<std::uintptr_t>(_ReturnAddress()),key,pcm,input);
}
bool install_hooks(HMODULE module)noexcept {
    const auto status=MH_Initialize();
    if(status!=MH_OK&&status!=MH_ERROR_ALREADY_INITIALIZED)return false;
    const auto base=reinterpret_cast<std::uintptr_t>(module);
    auto* rx=reinterpret_cast<void*>(base+receive.rva);
    auto* dec=reinterpret_cast<void*>(base+decoder.rva);
    void* first=nullptr;
    void* second=nullptr;
    if(MH_CreateHook(rx,reinterpret_cast<void*>(&receive_observed),&first)!=MH_OK||!first||
       MH_CreateHook(dec,reinterpret_cast<void*>(&decode_observed),&second)!=MH_OK||!second)return false;
    observation.receive_original=reinterpret_cast<Receive>(first);
    observation.decode_original=reinterpret_cast<Decode>(second);
    observation.receive_return=base+receiveCall.rva+receiveCall.bytes.size();
    observation.decode_return=base+decoderCall.rva+decoderCall.bytes.size();
    // Retain both trampolines even on partial failure. A reachable detour
    // forwards while active is null. Never uninitialize other hook owners.
    return MH_QueueEnableHook(rx)==MH_OK&&MH_QueueEnableHook(dec)==MH_OK&&MH_ApplyQueued()==MH_OK;
}
struct Service {
    std::mutex changes;
    VoiceAnalysisTuning tuning;
    bool wanted=false,attempted=false,failed=false;
    std::atomic<RemoteVoiceState> state{RemoteVoiceState::Off};
    RemoteVoiceState current_state()const noexcept {
        const auto value=state.load();
        if(value==RemoteVoiceState::Ready&&worker->mixer.contexts_unavailable.load())
            return RemoteVoiceState::Unavailable;
        return value;
    }
    void refresh()noexcept {
        state.store(!wanted?RemoteVoiceState::Off:failed?RemoteVoiceState::Declined:
                    worker?RemoteVoiceState::Ready:RemoteVoiceState::Starting);
    }
    void decline(const char* reason)noexcept {
        std::lock_guard<std::mutex> lock(changes);
        failed=true;
        refresh();
        log_event_lazy([&]{return std::string("remote-voice.declined reason=")+reason;});
    }
    Worker* worker=nullptr;
    VoiceSetup* setup=nullptr;
    const char* (*verify)(HMODULE)=source_identity;

    void apply()noexcept {
        refresh();
        if(!worker)return;
        if(!wanted)active.store(nullptr,std::memory_order_release);
        worker->enable(wanted,tuning);
        if(wanted)active.store(worker,std::memory_order_release);
    }
    static void prepare(void* context)noexcept {
        auto& self=*static_cast<Service*>(context);
        try{
            const auto module=GetModuleHandleW(nullptr);
            if(const auto* reason=self.verify(module))return self.decline(reason);
            if(const auto* reason=preload_automatic_voice())return self.decline(reason);
            auto pending=std::make_unique<Worker>(&observation);
            if(!pending->ready())return self.decline("worker");
            const auto started=pending->now_us();
            if(!install_hooks(module))return self.decline("hooks");
            const auto elapsed=pending->now_us()-started;
            {
                std::lock_guard<std::mutex> lock(self.changes);
                self.worker=pending.release();
                self.apply();
            }
            log_event_lazy([&]{return "remote-voice.ready samples-not-recorded install-us="+std::to_string(elapsed);});
        }catch(...){self.decline("initialization");}
    }
    void update(const ModSettings& settings)noexcept {
        std::lock_guard<std::mutex> lock(changes);
        wanted=settings.remote_voice_enabled;
        tuning={settings.sensitivity/100.f,settings.smoothing_ms};
        if(!wanted||attempted)return apply();
        attempted=true;
        refresh();
        HMODULE pinned=nullptr;
        if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                             reinterpret_cast<LPCWSTR>(&prepare),&pinned)){
            setup=new(std::nothrow) VoiceSetup(&prepare,this);
            if(setup&&setup->ready()){setup->request();return;}
        }
        failed=true;
        refresh();
        log_event("remote-voice.declined reason=setup");
    }
};
Service& service()noexcept {static Service instance;return instance;}
}
RemoteVoiceState status()noexcept {return service().current_state();}
void request(const ModSettings& settings)noexcept {
    service().update(settings);
}
}
