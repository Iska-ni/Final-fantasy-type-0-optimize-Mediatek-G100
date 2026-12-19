#pragma once
// Priority scheduler and synchronisation objects for the Type-0 PSP kernel layer.
//
// Pure logic: no guest memory, no CPU. A driver owns one CPU context per thread, asks dispatch()
// which thread runs, runs it until it makes a kernel call, and applies the outcome.
//
// Model (documented assumptions, not verified against hardware):
//  * Lower priority number = higher priority. Equal priorities are served first-come first-served.
//  * Switching happens only at kernel calls and at budget boundaries chosen by the driver (the driver
//    calls advance()/preempt()); a woken higher-priority thread preempts the running one.
//  * A preempted thread goes to the HEAD of its priority queue; a yielding thread to the tail.
//  * Time is virtual microseconds supplied by the driver.
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace type0 {

using Uid = std::uint32_t;

enum class ThreadState { Dormant, Ready, Running, Waiting, Dead };
enum class WaitReason { None, Delay, Sleep, Semaphore, Mutex, EventFlag };

struct ThreadInfo {
    Uid id{};
    std::string name;
    std::uint32_t entry{};
    int priority{};
    std::uint32_t stack_size{};
    std::uint32_t arg_size{};
    std::uint32_t arg_ptr{};
    ThreadState state{ThreadState::Dormant};
    WaitReason wait{WaitReason::None};
    Uid wait_object{};
    std::int32_t need{};
    std::optional<std::uint64_t> wake_time;
    int wakeup_count{};
    std::int32_t resume_value{};
    std::int32_t exit_code{};
    std::uint32_t event_bits{};      // pattern the thread waits for
    std::uint32_t event_mode{};
    std::uint32_t event_pattern{};   // pattern seen when the wait ended
    std::int64_t order{};
};

// Result of a call that may block the running thread. If blocked, the value the call finally returns
// is delivered later through take_resume_value().
struct CallResult {
    bool blocked{};
    std::int32_t value{};
};

class Scheduler {
public:
    // --- threads ---
    Uid create_thread(const std::string &name, std::uint32_t entry, int priority, std::uint32_t stack_size);
    std::int32_t start_thread(Uid id, std::uint32_t arg_size, std::uint32_t arg_ptr);
    void exit_running(std::int32_t code);
    const ThreadInfo *thread(Uid id) const;
    std::optional<Uid> running() const { return running_; }

    // --- selection ---
    std::optional<Uid> dispatch();      // picks (and marks Running) the best ready thread; idempotent while one runs
    bool preempt_requested() const;     // a ready thread outranks the running one
    void preempt();                     // running -> head of its ready queue
    void yield();                       // running -> tail of its ready queue
    std::int32_t take_resume_value(Uid id);

    // --- time ---
    std::uint64_t now() const { return now_; }
    void advance(std::uint64_t microseconds);  // moves time forward and fires due timers
    bool advance_to_next_timer();              // idle helper: jumps to the earliest timer; false if none
    bool idle_deadlock() const;                // nothing running, ready or timed
    std::optional<std::uint64_t> next_timer() const; // earliest pending wake-up time

    // --- delay / sleep ---
    CallResult delay(std::uint64_t microseconds);
    CallResult sleep();
    std::int32_t wakeup(Uid id);

    // --- semaphores ---
    Uid create_sema(const std::string &name, std::int32_t initial, std::int32_t maximum);
    std::int32_t delete_sema(Uid id);
    CallResult sema_wait(Uid id, std::int32_t need, std::optional<std::uint64_t> timeout_us);
    std::int32_t sema_poll(Uid id, std::int32_t need);
    std::int32_t sema_signal(Uid id, std::int32_t count);
    std::optional<std::int32_t> sema_count(Uid id) const;

    // --- mutexes (also used for lightweight mutexes) ---
    Uid create_mutex(const std::string &name, bool recursive);
    std::int32_t delete_mutex(Uid id);
    CallResult mutex_lock(Uid id, std::int32_t count, std::optional<std::uint64_t> timeout_us);
    std::int32_t mutex_trylock(Uid id, std::int32_t count);   // kOk, or kWouldBlock
    std::int32_t mutex_unlock(Uid id, std::int32_t count);
    std::optional<Uid> mutex_owner(Uid id) const;

    // --- event flags ---
    // Wait mode bits (UNVERIFIED, from memory of the SDK): 0x00 all bits, 0x01 any bit, 0x10 clear the
    // whole pattern when satisfied, 0x20 clear the waited bits when satisfied.
    static constexpr std::uint32_t kEvWaitOr = 0x01;
    static constexpr std::uint32_t kEvClearAll = 0x10;
    static constexpr std::uint32_t kEvClearBits = 0x20;
    Uid create_event_flag(const std::string &name, std::uint32_t initial);
    std::int32_t delete_event_flag(Uid id);
    std::int32_t set_event_flag(Uid id, std::uint32_t bits);
    std::int32_t clear_event_flag(Uid id, std::uint32_t keep_mask); // pattern &= keep_mask
    CallResult event_wait(Uid id, std::uint32_t bits, std::uint32_t mode, std::optional<std::uint64_t> timeout_us);
    std::int32_t event_poll(Uid id, std::uint32_t bits, std::uint32_t mode, std::uint32_t *pattern_out);
    std::uint32_t take_event_pattern(Uid thread);
    std::optional<std::uint32_t> event_pattern(Uid id) const;

    static constexpr std::int32_t kWouldBlock = -1; // "cannot complete now"; callers map it to the PSP error code once verified

    std::size_t thread_count() const { return threads_.size(); }

private:
    struct Sema {
        std::string name;
        std::int32_t count{};
        std::int32_t maximum{};
        std::deque<Uid> waiters;
    };

    struct Mutex {
        std::string name;
        bool recursive{};
        std::optional<Uid> owner;
        std::int32_t count{};
        std::deque<Uid> waiters;
    };
    struct EventFlag {
        std::string name;
        std::uint32_t pattern{};
        std::deque<Uid> waiters;
    };
    static bool event_satisfied(std::uint32_t pattern, std::uint32_t bits, std::uint32_t mode);
    void serve_event(Uid id);
    void serve_mutex(Uid id);
    void apply_event_clear(EventFlag &f, std::uint32_t bits, std::uint32_t mode);

    ThreadInfo *find(Uid id);
    void make_ready(Uid id, std::int32_t value, bool at_head = false);
    void block_running(WaitReason reason, Uid object, std::int32_t need, std::optional<std::uint64_t> timeout);
    void drop_from_wait_queue(ThreadInfo &t);
    void serve_sema(Uid id);

    std::map<Uid, ThreadInfo> threads_;
    std::map<Uid, Sema> semas_;
    std::map<Uid, Mutex> mutexes_;
    std::map<Uid, EventFlag> events_;
    std::optional<Uid> running_;
    Uid next_uid_{0x1000};
    std::uint64_t now_{0};
    std::uint64_t next_order_{1};
    std::int64_t head_order_{0};
};

} // namespace type0
