#include "scheduler.hpp"

#include "kernel_errors.hpp"

#include <algorithm>

namespace type0 {

ThreadInfo *Scheduler::find(Uid id) {
    auto it = threads_.find(id);
    return it == threads_.end() ? nullptr : &it->second;
}

const ThreadInfo *Scheduler::thread(Uid id) const {
    auto it = threads_.find(id);
    return it == threads_.end() ? nullptr : &it->second;
}

Uid Scheduler::create_thread(const std::string &name, std::uint32_t entry, int priority, std::uint32_t stack_size) {
    ThreadInfo t;
    t.id = next_uid_++;
    t.name = name;
    t.entry = entry;
    t.priority = priority;
    t.stack_size = stack_size;
    threads_[t.id] = t;
    return t.id;
}

std::int32_t Scheduler::start_thread(Uid id, std::uint32_t arg_size, std::uint32_t arg_ptr) {
    ThreadInfo *t = find(id);
    if (t == nullptr) return kErrUnknownUid;
    if (t->state != ThreadState::Dormant) return kErrUnknownUid; // already started (exact error not verified)
    t->arg_size = arg_size;
    t->arg_ptr = arg_ptr;
    make_ready(id, 0);
    return kOk;
}

void Scheduler::exit_running(std::int32_t code) {
    if (!running_) return;
    ThreadInfo &t = threads_[*running_];
    t.state = ThreadState::Dead;
    t.exit_code = code;
    running_.reset();
}

void Scheduler::make_ready(Uid id, std::int32_t value, bool at_head) {
    ThreadInfo *t = find(id);
    if (t == nullptr) return;
    t->state = ThreadState::Ready;
    t->wait = WaitReason::None;
    t->wait_object = 0;
    t->wake_time.reset();
    t->resume_value = value;
    t->order = at_head ? --head_order_ : static_cast<std::int64_t>(next_order_++);
}

std::optional<Uid> Scheduler::dispatch() {
    if (running_) return running_;
    const ThreadInfo *best = nullptr;
    for (const auto &[id, t] : threads_) {
        if (t.state != ThreadState::Ready) continue;
        if (best == nullptr || t.priority < best->priority ||
            (t.priority == best->priority && (t.order < best->order || (t.order == best->order && t.id < best->id)))) {
            best = &t;
        }
    }
    if (best == nullptr) return std::nullopt;
    running_ = best->id;
    threads_[best->id].state = ThreadState::Running;
    return running_;
}

bool Scheduler::preempt_requested() const {
    if (!running_) return false;
    const int p = threads_.at(*running_).priority;
    for (const auto &[id, t] : threads_) {
        if (t.state == ThreadState::Ready && t.priority < p) return true;
    }
    return false;
}

void Scheduler::preempt() {
    if (!running_) return;
    const Uid id = *running_;
    running_.reset();
    make_ready(id, threads_[id].resume_value, true);
}

void Scheduler::yield() {
    if (!running_) return;
    const Uid id = *running_;
    running_.reset();
    make_ready(id, 0, false);
}

std::int32_t Scheduler::take_resume_value(Uid id) {
    ThreadInfo *t = find(id);
    if (t == nullptr) return 0;
    const std::int32_t v = t->resume_value;
    t->resume_value = 0;
    return v;
}

void Scheduler::block_running(WaitReason reason, Uid object, std::int32_t need, std::optional<std::uint64_t> timeout) {
    ThreadInfo &t = threads_[*running_];
    t.state = ThreadState::Waiting;
    t.wait = reason;
    t.wait_object = object;
    t.need = need;
    if (timeout) t.wake_time = now_ + *timeout; else t.wake_time.reset();
    running_.reset();
}

void Scheduler::drop_from_wait_queue(ThreadInfo &t) {
    if (t.wait == WaitReason::Mutex) {
        auto it = mutexes_.find(t.wait_object);
        if (it != mutexes_.end()) {
            auto &w = it->second.waiters;
            w.erase(std::remove(w.begin(), w.end(), t.id), w.end());
        }
    } else if (t.wait == WaitReason::EventFlag) {
        auto it = events_.find(t.wait_object);
        if (it != events_.end()) {
            auto &w = it->second.waiters;
            w.erase(std::remove(w.begin(), w.end(), t.id), w.end());
        }
    }
    if (t.wait == WaitReason::Semaphore) {
        auto it = semas_.find(t.wait_object);
        if (it != semas_.end()) {
            auto &w = it->second.waiters;
            w.erase(std::remove(w.begin(), w.end(), t.id), w.end());
        }
    }
}

void Scheduler::advance(std::uint64_t microseconds) {
    now_ += microseconds;
    std::vector<Uid> due;
    for (const auto &[id, t] : threads_) {
        if (t.state == ThreadState::Waiting && t.wake_time && *t.wake_time <= now_) due.push_back(id);
    }
    // Wake in order of due time, then id, so results do not depend on map iteration luck.
    std::sort(due.begin(), due.end(), [&](Uid a, Uid b) {
        const auto ta = *threads_[a].wake_time, tb = *threads_[b].wake_time;
        return ta != tb ? ta < tb : a < b;
    });
    for (Uid id : due) {
        ThreadInfo &t = threads_[id];
        const WaitReason reason = t.wait;
        drop_from_wait_queue(t);
        make_ready(id, reason == WaitReason::Delay ? kOk : kErrWaitTimeout);
    }
}

bool Scheduler::advance_to_next_timer() {
    std::optional<std::uint64_t> next;
    for (const auto &[id, t] : threads_) {
        if (t.state == ThreadState::Waiting && t.wake_time && (!next || *t.wake_time < *next)) next = t.wake_time;
    }
    if (!next) return false;
    advance(*next > now_ ? *next - now_ : 0);
    return true;
}

std::optional<std::uint64_t> Scheduler::next_timer() const {
    std::optional<std::uint64_t> next;
    for (const auto &[id, t] : threads_) {
        if (t.state == ThreadState::Waiting && t.wake_time && (!next || *t.wake_time < *next)) next = t.wake_time;
    }
    return next;
}

bool Scheduler::idle_deadlock() const {
    if (running_) return false;
    for (const auto &[id, t] : threads_) {
        if (t.state == ThreadState::Ready) return false;
        if (t.state == ThreadState::Waiting && t.wake_time) return false;
    }
    return true;
}

CallResult Scheduler::delay(std::uint64_t microseconds) {
    if (!running_) return {false, kErrUnknownUid};
    block_running(WaitReason::Delay, 0, 0, microseconds);
    return {true, 0};
}

CallResult Scheduler::sleep() {
    if (!running_) return {false, kErrUnknownUid};
    ThreadInfo &t = threads_[*running_];
    if (t.wakeup_count > 0) {
        --t.wakeup_count;
        return {false, kOk};
    }
    block_running(WaitReason::Sleep, 0, 0, std::nullopt);
    return {true, 0};
}

std::int32_t Scheduler::wakeup(Uid id) {
    ThreadInfo *t = find(id);
    if (t == nullptr) return kErrUnknownUid;
    if (t->state == ThreadState::Waiting && t->wait == WaitReason::Sleep) {
        make_ready(id, kOk);
    } else {
        ++t->wakeup_count;
    }
    return kOk;
}

Uid Scheduler::create_sema(const std::string &name, std::int32_t initial, std::int32_t maximum) {
    const Uid id = next_uid_++;
    semas_[id] = Sema{name, initial, maximum, {}};
    return id;
}

std::int32_t Scheduler::delete_sema(Uid id) {
    auto it = semas_.find(id);
    if (it == semas_.end()) return kErrUnknownUid;
    const std::deque<Uid> waiters = it->second.waiters;
    semas_.erase(it);
    for (Uid w : waiters) make_ready(w, kErrWaitDeleted);
    return kOk;
}

void Scheduler::serve_sema(Uid id) {
    Sema &s = semas_[id];
    while (!s.waiters.empty()) {
        const Uid w = s.waiters.front();
        ThreadInfo &t = threads_[w];
        if (s.count < t.need) break; // strict FIFO: a large request at the head blocks later ones
        s.count -= t.need;
        s.waiters.pop_front();
        make_ready(w, kOk);
    }
}

CallResult Scheduler::sema_wait(Uid id, std::int32_t need, std::optional<std::uint64_t> timeout_us) {
    auto it = semas_.find(id);
    if (!running_) return {false, kErrUnknownUid};
    if (it == semas_.end()) return {false, kErrUnknownUid};
    Sema &s = it->second;
    if (s.waiters.empty() && s.count >= need) {
        s.count -= need;
        return {false, kOk};
    }
    s.waiters.push_back(*running_);
    block_running(WaitReason::Semaphore, id, need, timeout_us);
    return {true, 0};
}

std::int32_t Scheduler::sema_poll(Uid id, std::int32_t need) {
    auto it = semas_.find(id);
    if (it == semas_.end()) return kErrUnknownUid;
    Sema &s = it->second;
    if (s.waiters.empty() && s.count >= need) {
        s.count -= need;
        return kOk;
    }
    return -1; // "would block"; the caller maps this to the PSP error code once verified
}

std::int32_t Scheduler::sema_signal(Uid id, std::int32_t count) {
    auto it = semas_.find(id);
    if (it == semas_.end()) return kErrUnknownUid;
    it->second.count += count;
    if (it->second.count > it->second.maximum) it->second.count = it->second.maximum;
    serve_sema(id);
    return kOk;
}

std::optional<std::int32_t> Scheduler::sema_count(Uid id) const {
    auto it = semas_.find(id);
    if (it == semas_.end()) return std::nullopt;
    return it->second.count;
}

// ---------------------------------------------------------------------------------- mutexes
Uid Scheduler::create_mutex(const std::string &name, bool recursive) {
    const Uid id = next_uid_++;
    mutexes_[id] = Mutex{name, recursive, std::nullopt, 0, {}};
    return id;
}

std::int32_t Scheduler::delete_mutex(Uid id) {
    auto it = mutexes_.find(id);
    if (it == mutexes_.end()) return kErrUnknownUid;
    const std::deque<Uid> waiters = it->second.waiters;
    mutexes_.erase(it);
    for (Uid w : waiters) make_ready(w, kErrWaitDeleted);
    return kOk;
}

CallResult Scheduler::mutex_lock(Uid id, std::int32_t count, std::optional<std::uint64_t> timeout_us) {
    auto it = mutexes_.find(id);
    if (!running_ || it == mutexes_.end()) return {false, kErrUnknownUid};
    Mutex &m = it->second;
    if (!m.owner) {
        m.owner = *running_;
        m.count = count;
        return {false, kOk};
    }
    if (*m.owner == *running_) {
        if (!m.recursive) return {false, kWouldBlock}; // locking a non-recursive mutex twice: error (code not verified)
        m.count += count;
        return {false, kOk};
    }
    m.waiters.push_back(*running_);
    threads_[*running_].need = count;
    block_running(WaitReason::Mutex, id, count, timeout_us);
    return {true, 0};
}

std::int32_t Scheduler::mutex_trylock(Uid id, std::int32_t count) {
    auto it = mutexes_.find(id);
    if (!running_ || it == mutexes_.end()) return kErrUnknownUid;
    Mutex &m = it->second;
    if (!m.owner) {
        m.owner = *running_;
        m.count = count;
        return kOk;
    }
    if (*m.owner == *running_ && m.recursive) {
        m.count += count;
        return kOk;
    }
    return kWouldBlock;
}

void Scheduler::serve_mutex(Uid id) {
    Mutex &m = mutexes_[id];
    if (m.owner || m.waiters.empty()) return;
    const Uid w = m.waiters.front();
    m.waiters.pop_front();
    m.owner = w;
    m.count = threads_[w].need;
    make_ready(w, kOk);
}

std::int32_t Scheduler::mutex_unlock(Uid id, std::int32_t count) {
    auto it = mutexes_.find(id);
    if (!running_ || it == mutexes_.end()) return kErrUnknownUid;
    Mutex &m = it->second;
    if (!m.owner || *m.owner != *running_ || m.count < count) return kWouldBlock; // not the owner: error (code not verified)
    m.count -= count;
    if (m.count == 0) {
        m.owner.reset();
        serve_mutex(id);
    }
    return kOk;
}

std::optional<Uid> Scheduler::mutex_owner(Uid id) const {
    auto it = mutexes_.find(id);
    return it == mutexes_.end() ? std::nullopt : it->second.owner;
}

// ------------------------------------------------------------------------------ event flags
Uid Scheduler::create_event_flag(const std::string &name, std::uint32_t initial) {
    const Uid id = next_uid_++;
    events_[id] = EventFlag{name, initial, {}};
    return id;
}

std::int32_t Scheduler::delete_event_flag(Uid id) {
    auto it = events_.find(id);
    if (it == events_.end()) return kErrUnknownUid;
    const std::deque<Uid> waiters = it->second.waiters;
    events_.erase(it);
    for (Uid w : waiters) make_ready(w, kErrWaitDeleted);
    return kOk;
}

bool Scheduler::event_satisfied(std::uint32_t pattern, std::uint32_t bits, std::uint32_t mode) {
    return (mode & kEvWaitOr) ? (pattern & bits) != 0 : (pattern & bits) == bits;
}

void Scheduler::apply_event_clear(EventFlag &f, std::uint32_t bits, std::uint32_t mode) {
    if (mode & kEvClearAll) f.pattern = 0;
    else if (mode & kEvClearBits) f.pattern &= ~bits;
}

void Scheduler::serve_event(Uid id) {
    EventFlag &f = events_[id];
    for (auto it = f.waiters.begin(); it != f.waiters.end();) {
        ThreadInfo &t = threads_[*it];
        if (event_satisfied(f.pattern, t.event_bits, t.event_mode)) {
            t.event_pattern = f.pattern;
            apply_event_clear(f, t.event_bits, t.event_mode);
            const Uid w = *it;
            it = f.waiters.erase(it);
            make_ready(w, kOk);
        } else {
            ++it;
        }
    }
}

std::int32_t Scheduler::set_event_flag(Uid id, std::uint32_t bits) {
    auto it = events_.find(id);
    if (it == events_.end()) return kErrUnknownUid;
    it->second.pattern |= bits;
    serve_event(id);
    return kOk;
}

std::int32_t Scheduler::clear_event_flag(Uid id, std::uint32_t keep_mask) {
    auto it = events_.find(id);
    if (it == events_.end()) return kErrUnknownUid;
    it->second.pattern &= keep_mask;
    return kOk;
}

CallResult Scheduler::event_wait(Uid id, std::uint32_t bits, std::uint32_t mode, std::optional<std::uint64_t> timeout_us) {
    auto it = events_.find(id);
    if (!running_ || it == events_.end()) return {false, kErrUnknownUid};
    EventFlag &f = it->second;
    ThreadInfo &t = threads_[*running_];
    if (event_satisfied(f.pattern, bits, mode)) {
        t.event_pattern = f.pattern;
        apply_event_clear(f, bits, mode);
        return {false, kOk};
    }
    t.event_bits = bits;
    t.event_mode = mode;
    f.waiters.push_back(*running_);
    block_running(WaitReason::EventFlag, id, 0, timeout_us);
    return {true, 0};
}

std::int32_t Scheduler::event_poll(Uid id, std::uint32_t bits, std::uint32_t mode, std::uint32_t *pattern_out) {
    auto it = events_.find(id);
    if (it == events_.end()) return kErrUnknownUid;
    EventFlag &f = it->second;
    if (pattern_out != nullptr) *pattern_out = f.pattern;
    if (!event_satisfied(f.pattern, bits, mode)) return kWouldBlock;
    apply_event_clear(f, bits, mode);
    return kOk;
}

std::uint32_t Scheduler::take_event_pattern(Uid thread) {
    ThreadInfo *t = find(thread);
    return t == nullptr ? 0u : t->event_pattern;
}

std::optional<std::uint32_t> Scheduler::event_pattern(Uid id) const {
    auto it = events_.find(id);
    if (it == events_.end()) return std::nullopt;
    return it->second.pattern;
}

} // namespace type0
