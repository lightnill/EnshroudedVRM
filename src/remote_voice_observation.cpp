#include "remote_voice_observation.hpp"
#include "local_voice_copy.hpp"
#include "runtime_log.hpp"
#include <algorithm>

namespace evrm::remote_voice {
namespace {
struct Batch {
    void* client;
    std::uint64_t session,records=0;
    bool queued=false;
};
thread_local Batch* current=nullptr;

template<class T>
bool borrow(std::uintptr_t address,std::size_t offset,T& value)noexcept {
    return address&&offset<=UINTPTR_MAX-address&&
        copy_borrowed_voice_bytes(reinterpret_cast<const void*>(address+offset),&value,sizeof value);
}
bool inspect(Observation& obs,Worker& worker,Batch& batch,void* key,VoiceFloatSpan* pcm,
             const OpusSpan* input,std::int64_t result,std::uint64_t now)noexcept {
    if(result!=samples)++obs.other_results;
    OpusSpan opus{};
    if(!copy_borrowed_voice_bytes(input,&opus,sizeof opus))return false;
    if(opus.size<=1){++obs.concealed;return false;}
    if(result!=samples||!key||!opus.data||!worker.mixer.mask())return false;
    struct Table {std::uintptr_t base;std::uint64_t count;} view{};
    if(!borrow(reinterpret_cast<std::uintptr_t>(batch.client),base_offset,view))return false;
    obs.slot_count.store(view.count,std::memory_order_relaxed);
    if(view.count!=slots)worker.unexpected_count.store(true,std::memory_order_relaxed);
    if(!view.base||!view.count||view.count>64||view.base>UINTPTR_MAX-stride*view.count)return false;
    const auto address=reinterpret_cast<std::uintptr_t>(key);
    unsigned slot=slots;
    for(unsigned i=0;i<view.count;++i){
        std::uintptr_t candidate=0;
        if(!borrow(view.base,i*stride+decoder_offset,candidate))return false;
        if(candidate==address){
            if(i>=slots){++obs.out_of_range;return false;}
            if(slot!=slots)return false;
            slot=i;
        }
    }
    if(slot==slots){++obs.missing;return false;}
    const auto token=worker.mixer.token(slot);
    if(!token)return false;
    Record block;
    block.decoder_key=address; // Compare only. Never follow the wrapper.
    if(!borrow(view.base,slot*stride,block.stream_key)||!block.stream_key)return false;
    VoiceFloatSpan span{};
    if(!copy_borrowed_voice_bytes(pcm,&span,sizeof span)||span.count!=samples)return false;
    ++obs.copies;
    if(!copy_borrowed_voice_bytes(span.data,block.pcm.samples.data(),sizeof block.pcm.samples)||
       !summarize_voice_frame(1,block.pcm.samples.data(),samples).valid)return false;
    block.pcm.epoch=token;
    block.pcm.timestamp_us=now;
    if(batch.session!=worker.session.load()||!worker.mixer.submit(slot,block))return false;
    obs.arrival(slot,now);
    ++obs.queued;
    return true;
}
}
void Observation::HookThreads::note()noexcept {
    const auto tid=GetCurrentThreadId();
    auto id=first.load(std::memory_order_relaxed);
    if(!id&&first.compare_exchange_strong(id,tid,std::memory_order_relaxed))return;
    if(id!=tid)second_thread_seen.store(true,std::memory_order_relaxed);
}
void Observation::present()noexcept {
    latest_present.store(GetCurrentThreadId(),std::memory_order_relaxed);
    present_threads.note();
}
void Observation::arrival(unsigned slot,std::uint64_t now)noexcept {
    auto& stamp=last_arrival[slot];
    auto last=stamp.load(std::memory_order_relaxed);
    // Concurrent callbacks can finish out of timestamp order.
    while(last<=now){
        if(!stamp.compare_exchange_weak(last,now,std::memory_order_relaxed))continue;
        if(!last)return;
        const auto gap=now-last;
        gap_us[slot].store(gap,std::memory_order_relaxed);
        const unsigned bucket=gap<=15000?0:gap<=30000?1:gap<=60000?2:gap<=100000?3:4;
        gaps[bucket].fetch_add(1,std::memory_order_relaxed);
        return;
    }
}
void Observation::report(const Mixer& mixer,ReportState state,std::string& previous)const noexcept {
    // Cumulative counters only. Never include identifiers, audio or per-slot rows.
    try{
        std::uint64_t gap=0,processed=0,resets=0,discarded=0;
        for(unsigned i=0;i<slots;++i){
            gap=std::max(gap,gap_us[i].load());
            const auto& stats=mixer.stats(i);
            processed+=stats.processed;resets+=stats.resets;discarded+=stats.discarded;
        }
        using std::to_string;
        auto row="remote-voice.counts packets="+to_string(packets)+" records="+to_string(records)+
            " concealed="+to_string(concealed)+" other-results="+to_string(other_results)+
            " missing="+to_string(missing)+" slots="+to_string(slot_count)+" copies="+to_string(copies)+
            " queued="+to_string(queued)+" signals="+to_string(signals)+" inspection-us="+to_string(inspection_us)+
            " last-records="+to_string(last_packet_records)+" max-records="+to_string(max_records)+
            " max-last-gap-us="+to_string(gap)+" processed="+to_string(processed)+" resets="+to_string(resets)+
            " discarded="+to_string(discarded)+" dropped="+to_string(mixer.drops())+
            " contexts="+to_string(mixer.allocated)+" receive-second-thread-seen="+to_string(state.receive)+
            " decode-second-thread-seen="+to_string(state.decode)+
            " present-second-thread-seen="+to_string(state.present)+
            " receive-off-present-thread="+to_string(state.off_present)+
            " gap-le15ms="+to_string(gaps[0])+" gap-le30ms="+to_string(gaps[1])+
            " gap-le60ms="+to_string(gaps[2])+" gap-le100ms="+to_string(gaps[3])+" gap-gt100ms="+to_string(gaps[4])+
            " creation-deferrals="+to_string(mixer.creation_deferrals)+" max-creation-us="+to_string(mixer.max_creation_us)+
            " active-slots="+to_string(state.active_slots)+" out-of-range="+to_string(out_of_range);
        if(row==previous)return;
        log_event(row);
        previous=std::move(row);
    }catch(...){/* Optional diagnostic formatting must not stop analysis. */}
}
void Observation::packet(Worker& worker,std::uintptr_t caller,void* client,const OpusSpan* data)noexcept {
    if(caller!=receive_return)return receive_original(client,data);
    const auto incoming=GetLastError();
    Batch batch{client,worker.session.load()};
    auto* previous=current;
    current=&batch;
    const auto presenter=latest_present.load(std::memory_order_relaxed);
    if(presenter&&presenter!=GetCurrentThreadId())receive_off_present.store(true,std::memory_order_relaxed);
    receive_threads.note();
    ++packets;
    SetLastError(incoming);
    __try { receive_original(client,data); }
    __finally { current=previous; }
    const auto error=GetLastError();
    auto peak=max_records.load(std::memory_order_relaxed);
    while(peak<batch.records&&!max_records.compare_exchange_weak(peak,batch.records,std::memory_order_relaxed)){}
    last_packet_records.store(batch.records,std::memory_order_relaxed);
    if(batch.queued){worker.signal();++signals;}
    SetLastError(error);
}
std::int64_t Observation::decoded(Worker& worker,std::uintptr_t caller,void* key,VoiceFloatSpan* pcm,
                                  const OpusSpan* input)noexcept {
    const auto result=decode_original(key,pcm,input);
    const auto error=GetLastError();
    if(caller==decode_return&&current&&current->session==worker.session.load()&&(current->session&1)){
        const auto now=worker.now_us();
        decode_threads.note();
        ++current->records;
        ++records;
        if(inspect(*this,worker,*current,key,pcm,input,result,now))current->queued=true;
        inspection_us.fetch_add(worker.now_us()-now,std::memory_order_relaxed);
    }
    SetLastError(error);
    return result;
}
}
