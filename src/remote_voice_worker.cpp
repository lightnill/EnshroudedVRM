#include "remote_voice_worker.hpp"
#include "runtime_log.hpp"
#include "remote_voice_observation.hpp"
#include <algorithm>
#include <cstring>

namespace evrm::remote_voice {
static_assert(std::atomic<std::uint64_t>::is_always_lock_free&&std::atomic<std::uint16_t>::is_always_lock_free);
bool Queue::push(Record& block,unsigned depth)noexcept {
    // A second pump thread may drop its own record, never wait for a producer.
    if(producer_.test_and_set(std::memory_order_acquire)){++dropped;return false;}
    block.pcm.sequence=++sequence_;
    bool queued=false;
    for(unsigned attempt=0;attempt<2&&!queued;++attempt){
        Cell* target=nullptr;
        auto oldest=UINT64_MAX;
        for(unsigned i=0;i<depth;++i){
            auto& cell=cells_[i];
            const auto order=cell.order.load(std::memory_order_acquire);
            if(order<oldest){target=&cell;oldest=order;if(!order)break;}
        }
        if(!target||!target->order.compare_exchange_strong(oldest,UINT64_MAX))continue;
        if(oldest)++dropped;
        target->record=block;
        target->order.store(sequence_,std::memory_order_release);
        published_.store(sequence_,std::memory_order_release);
        queued=true;
    }
    producer_.clear(std::memory_order_release);
    if(!queued)++dropped;
    return queued;
}
bool Queue::pop(Record& out)noexcept {
    // Ignore arrivals during the scan. Otherwise we could miss an earlier
    // arrival in an already inspected cell and return a later one first.
    const auto through=published_.load(std::memory_order_acquire);
    auto oldest=UINT64_MAX;
    Cell* target=nullptr;
    for(auto& cell:cells_){
        const auto order=cell.order.load(std::memory_order_acquire);
        if(order&&order<=through&&order<oldest){target=&cell;oldest=order;}
    }
    if(!target||!target->order.compare_exchange_strong(oldest,UINT64_MAX))return false;
    out=target->record;
    target->order.store(0,std::memory_order_release);
    return true;
}
#ifdef EVRM_TEST_QUEUE_INTERLEAVING
extern thread_local const Queue* observed_empty;
#endif
bool Queue::empty()const noexcept {
#ifdef EVRM_TEST_QUEUE_INTERLEAVING
    // The fixture publishes between the empty observation and the next pop.
    if(observed_empty==this){observed_empty=nullptr;return true;}
#endif
    for(const auto& cell:cells_)if(cell.order.load(std::memory_order_acquire))return false;
    return true;
}
MouthSnapshot visible(MouthSnapshot value,std::uint64_t first_seen,std::uint64_t now)noexcept {
    if(!first_seen||value.timestamp_us<=first_seen||now<value.timestamp_us)return {};
    const auto age=now-value.timestamp_us;
    if(age>=180000)return {};
    if(age>80000)for(auto& w:value.weights)w*=float(180000-age)/100000.f;
    return value;
}
Mixer::Mixer(Limits limits)noexcept:limits_(limits){
    limits_.contexts=std::clamp(limits.contexts,1u,slots);
    limits_.depth=std::clamp(limits.depth,2u,Queue::capacity);
    limits_.blocks_per_turn=std::max(limits.blocks_per_turn,1u);
    configure({});
}
void Mixer::configure(VoiceAnalysisTuning tuning)noexcept {
    std::uint32_t bits;
    std::memcpy(&bits,&tuning.sensitivity,sizeof bits);
    tuning_.store((std::uint64_t(tuning.smoothing_ms)<<32)|bits,std::memory_order_release);
}
void Mixer::set_mask(std::uint16_t mask,std::uint64_t for_session)noexcept {
    if(!(for_session&1)||for_session!=session.load())return;
    const bool fresh=published_session_.load()!=for_session;
    if(!fresh&&mask==mask_.load())return;
    const auto old=mask_.exchange(mask,std::memory_order_acq_rel);
    const auto removed=fresh?old:old&~mask;
    for(unsigned i=0;i<slots;++i)if(removed&(1u<<i))++speakers_[i].generation;
    if(fresh)published_session_.store(for_session);
}
std::uint64_t Mixer::token(unsigned i)const noexcept {
    return i<slots&&(mask()&(1u<<i))?speakers_[i].generation.load(std::memory_order_acquire):0;
}
bool Mixer::submit(unsigned i,Record& block)noexcept {
    return block.pcm.epoch&&block.pcm.epoch==token(i)&&speakers_[i].queue.push(block,limits_.depth);
}
MouthSnapshot Mixer::snapshot(const Viewer& viewer,std::uint64_t now)const noexcept {
    const unsigned slot=viewer.connection&connection_mask;
    MouthSnapshot out;
    if(!token(slot)||!speakers_[slot].mouth.read(out)||out.epoch!=token(slot))return {};
    return visible(out,viewer.first_seen_us,now);
}
void Mixer::Speaker::pause()noexcept {
    if(!last)return;
    analyser->reset();
    last=stamp=sequence=0;
    ++stats.resets;
}
bool Mixer::retire_failed(Speaker& s)noexcept {
    if(!s.analyser||s.analyser->ready())return false;
    if(!sdk_reported_){
        sdk_reported_=true;
        log_event_lazy([&]{return std::string("remote-voice.context reason=")+s.analyser->diagnostic();});
    }
    s.last=s.stamp=s.sequence=0;
    s.mouth.publish({});
    s.analyser.reset();
    if(--allocated==0)contexts_unavailable=true;
    return true;
}
bool Mixer::defer_creation(Speaker& s)noexcept {
    if(!creation_finished_us_||clock_.now_us()>=creation_finished_us_+50000)return false;
    // One deferral per waiting speaker per spacing interval. Polls of the
    // same pending queue must not inflate this counter.
    // An arrival can race the empty check. It affects the counter only,
    // never permission to pop while creation is deferred.
    if(s.deferred_after!=creation_finished_us_&&!s.queue.empty()){
        s.deferred_after=creation_finished_us_;
        ++creation_deferrals;
    }
    return true;
}
bool Mixer::acquire(Speaker& s)noexcept {
    retire_failed(s);
    if(!s.analyser){
        if(allocated.load()<limits_.contexts){
            if(defer_creation(s))return false;
            creation_started_us_=clock_.now_us();
            s.analyser.reset(new(std::nothrow) VoiceVowelAnalyser);
            // Leave the shared SDK lock available for local voice between
            // expensive creates. Measure from completion, even after failure.
            creation_finished_us_=clock_.now_us();
            max_creation_us=std::max(max_creation_us,creation_finished_us_-creation_started_us_);
            if(!s.analyser){
                if(!allocated.load())contexts_unavailable=true;
                return false;
            }
            ++allocated;
        }else{
            // Only recycle a reset, idle context. A flood cannot evict a talker.
            for(auto& other:speakers_)if(other.analyser&&!other.last&&!retire_failed(other)){
                s.analyser=std::move(other.analyser);break;
            }
        }
    }
    if(!s.analyser||retire_failed(s))return false;
    if(contexts_unavailable.load(std::memory_order_relaxed))contexts_unavailable=false;
    return true;
}
void Mixer::consume(unsigned i,Record& record,std::uint64_t now)noexcept {
    auto& s=speakers_[i];
    auto& b=record.pcm;
    const auto arrival=b.timestamp_us;
    if(!arrival||arrival>now||now-arrival>limits_.max_age_us||b.epoch!=token(i)||!acquire(s)||b.epoch!=token(i)){
        ++s.stats.discarded;return;
    }
    if(s.epoch!=b.epoch||s.decoder_key!=record.decoder_key||s.stream_key!=record.stream_key||
       (s.last&&(arrival<s.last||arrival-s.last>=100000||b.sequence!=s.sequence+1)))s.pause();
    if(retire_failed(s)){++s.stats.discarded;return;}
    s.epoch=b.epoch;s.decoder_key=record.decoder_key;s.stream_key=record.stream_key;
    s.last=arrival;s.sequence=b.sequence;
    // Synthesize only analyser ordering. Never advance a publication into
    // the future or across a renderer first-seen boundary.
    b.timestamp_us=s.stamp=std::max(arrival,s.stamp+1);
    const auto bits=tuning_.load(std::memory_order_acquire);
    const auto low=std::uint32_t(bits);
    VoiceAnalysisTuning tuning;
    std::memcpy(&tuning.sensitivity,&low,sizeof low);
    tuning.smoothing_ms=std::uint32_t(bits>>32);
    auto mouth=s.analyser->consume(b,tuning);
    if(retire_failed(s)){++s.stats.discarded;return;}
    mouth.timestamp_us=arrival;
    if(token(i)==b.epoch)s.mouth.publish(mouth);
    ++s.stats.processed;
}
unsigned Mixer::iterate(std::uint64_t now)noexcept {
    const auto start=clock_.now_us();
    for(unsigned i=0;i<slots;++i){
        auto& s=speakers_[i];
        if(s.last&&(s.epoch!=token(i)||(now>=s.last&&now-s.last>=100000)))s.pause();
        retire_failed(s);
    }
    unsigned count=0,misses=0;
    Record record;
    while(count<limits_.blocks_per_turn&&misses<slots){
        if(count&&clock_.now_us()-start>=limits_.budget_us)break;
        const unsigned i=cursor_;
        cursor_=(cursor_+1)%slots;
        // Leave waiting audio in its bounded queue. Never sleep here or
        // delay another speaker whose context is already available.
        auto& speaker=speakers_[i];
        if(!speaker.analyser&&token(i)&&allocated.load()<limits_.contexts&&defer_creation(speaker)){
            ++misses;
            continue;
        }
        if(!speaker.queue.pop(record)){++misses;continue;}
        ++count;misses=0;
        consume(i,record,std::max(now,clock_.now_us()));
    }
    return count;
}
bool Mixer::empty()const noexcept {
    for(const auto& s:speakers_)if(!s.queue.empty())return false;
    return true;
}
std::uint64_t Mixer::drops()const noexcept {
    std::uint64_t total=0;
    for(const auto& s:speakers_)total+=s.queue.dropped;
    return total;
}
Worker::Worker(Observation* observation)noexcept:observation_(observation){
    session=0;
    if(!clock_.valid())return;
    event_=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if(event_)try{thread_=std::thread([this]{run();});}catch(...){}
}
Worker::~Worker(){
    stop_=true;signal();
    if(thread_.joinable())thread_.join();
    if(event_)CloseHandle(event_);
}
void Worker::note_present()noexcept {
    if(observation_)observation_->present();
}
void Worker::clear_present()noexcept {
    const auto current=session.load();
    if(!(current&1))return;
    std::lock_guard<std::mutex> guard(present_mutex);
    mixer.set_mask(0,current);
}
void Worker::enable(bool enabled,VoiceAnalysisTuning tuning)noexcept {
    mixer.configure(tuning);
    if(bool(session.load()&1)==enabled)return;
    ++session;
    signal();
}
void Worker::signal()noexcept {if(event_)SetEvent(event_);}
bool ReportCadence::due(std::uint64_t enabled_session,std::uint64_t now,ReportState state)noexcept {
    constexpr std::uint64_t second=1000000,steady=30*second;
    if(session!=enabled_session){
        session=enabled_session;
        start=now;
        next=now+second;
    }
    const bool transition=state.active_slots!=last.active_slots||state.receive!=last.receive||
        state.decode!=last.decode||state.present!=last.present||state.off_present!=last.off_present;
    last=state;
    // Immediate diagnostics do not move the periodic deadline.
    if(now<next)return transition;
    next=now+(now-start<steady?second:steady);
    return true;
}
void Worker::run()noexcept {
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    bool reported=false;
    std::string previous_counts;
    ReportCadence cadence;
    while(!stop_){
        const auto before=session.load();
        const auto now=now_us();
        mixer.iterate(now);
        if(observation_&&(before&1)&&before==session.load()){
            ReportState state;
            for(auto bits=mixer.mask();bits;bits&=bits-1)++state.active_slots;
            state.receive=observation_->receive_threads.second_thread_seen.load();
            state.decode=observation_->decode_threads.second_thread_seen.load();
            state.present=observation_->present_threads.second_thread_seen.load();
            state.off_present=observation_->receive_off_present.load();
            if(cadence.due(before,now,state))observation_->report(mixer,state,previous_counts);
        }
        if(!reported&&unexpected_count.load()){
            reported=true;log_event("remote-voice.unexpected-slot-count expected=16");
        }
        const bool idle=mixer.empty();
        parked_.store(idle&&!(before&1),std::memory_order_release);
        if(WaitForSingleObject(event_,!idle?1:(before&1)?10:INFINITE)==WAIT_FAILED)break;
        parked_=false;
    }
}
}
