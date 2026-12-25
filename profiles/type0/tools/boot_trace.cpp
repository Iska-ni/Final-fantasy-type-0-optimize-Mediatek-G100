// Headless boot trace: runs a prepared PRX in the framework interpreter with every import answered
// by a tiny fake kernel, and records what the game asks the system for, in order.
//
// This is a measurement tool, not a runtime. The fake kernel only exists to keep the guest moving
// far enough to see its next requests; every behaviour it invents is listed in the report so that
// nothing in the trace is mistaken for verified PSP behaviour.
//
//   g++ -std=c++20 -O2 -Iinclude profiles/type0/tools/boot_trace.cpp src/*.cpp -o boot_trace
//   PSPRECOMP_NIDS_CSV=configs/nids.csv ./boot_trace eboot.elf trace.txt [max_million_instructions]
//
// Output (trace.txt) holds import names, arguments, ASCII strings passed as arguments and counters.
// It never contains instruction bytes or code.
#include "psprecomp/allegrex_context.hpp"
#include "psprecomp/decoder.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/guest_memory.hpp"
#include "psprecomp/interpreter.hpp"
#include "psprecomp/nid_registry.hpp"
#include "psprecomp/runtime.hpp"
#include "disc_image.hpp"
#include "ge_analyzer.hpp"
#include "ge_soft_renderer.hpp"
#include "kernel_errors.hpp"
#include "scheduler.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iterator>
#include <memory>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace psprecomp;

namespace {

constexpr std::uint32_t kExitAddress = 0x08800100u; // registered as a function so the interpreter hands control back
// User memory: the image ends near 0x08C90780, so the private heap starts right after it and ends at the
// top of the 24 MiB user window.
constexpr std::uint32_t kHeapStart = 0x08C91000u;
constexpr std::uint32_t kHeapEnd = 0x0A000000u;
constexpr std::uint32_t kStuckThreshold = 4000u;

struct Thread {
    std::uint32_t uid{};
    std::uint32_t entry{};
    std::uint32_t priority{};
    std::uint32_t stack_base{};
    std::uint32_t stack_size{};
    std::uint32_t arg_size{};
    std::uint32_t arg_ptr{};
    std::string name;
};

struct ImportInfo {
    std::string library;
    std::uint32_t nid{};
    std::string name; // empty when the NID registry does not know it
};

struct World {
    Runtime *rt{};
    std::map<std::uint32_t, ImportInfo> stubs;
    std::map<std::uint32_t, Thread> threads;
    std::deque<std::uint32_t> ready;
    std::map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> blocks; // uid -> (addr, size)
    std::map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> fpls;   // uid -> (block size, block count)
    std::map<std::uint32_t, std::vector<std::uint32_t>> fpl_free;           // uid -> free block addresses
    std::map<std::uint32_t, std::string> fpl_names;
    type0::Scheduler sched;
    std::map<type0::Uid, std::uint32_t> stack_base;
    struct GuestCtx { AllegrexContext ctx; bool init{}; bool pending_resume{}; };
    std::map<type0::Uid, GuestCtx> gctx;
    bool blocked{};
    bool thread_ended{};
    std::uint64_t instr_acc{};
    std::string last_import;
    struct VFile { std::string path; std::vector<std::uint8_t> data; std::uint64_t size{}; bool have_data{}; std::uint32_t lba{}; };
    std::map<std::string, VFile> disc;                 // lower-case path -> file
    struct Fd { std::string key; std::uint64_t pos{}; };
    std::map<std::uint32_t, Fd> fds;
    std::uint32_t next_fd{3};
    bool halt{};
    struct IsoFd { bool raw{}; type0::DiscFile file; std::uint64_t pos{}; };
    std::map<std::uint32_t, IsoFd> iso_fds;
    std::map<std::uint32_t, std::uint32_t> lwmutex_by_workarea;
    std::map<type0::Uid, std::uint32_t> pending_event_out;
    std::map<type0::Uid, std::vector<std::uint8_t>> start_args;
    std::map<std::string, std::uint32_t> logged;                 // trace lines written per import
    struct GeEvent { std::uint32_t list{}, stall{}, id{}, words{}; bool update{}; std::string top; };
    std::vector<GeEvent> ge_events;
    std::map<std::uint32_t, std::uint64_t> ge_opcodes;            // opcode -> count over all captured lists
    std::map<std::uint32_t, std::uint32_t> ge_list_stall;         // list id -> list start address
    std::uint32_t next_ge_list{1};
    std::uint64_t ge_total_words{};
    std::uint64_t ge_events_not_listed{};
    struct GeCb { std::uint32_t signal_func{}, signal_arg{}, finish_func{}, finish_arg{}; };
    std::vector<GeCb> ge_callbacks;                                // index = id returned by sceGeSetCallback
    struct GeListState { std::uint32_t start{}, cbid{}; type0::GeAnalyzer::Cursor cur; };
    type0::GeAnalyzer ge;
    std::map<std::uint32_t, GeListState> ge_lists;
    struct SubIntr { std::uint32_t handler{}, arg{}; bool enabled{}; };
    std::map<std::uint32_t, SubIntr> vblank_handlers;              // handler number -> handler (interrupt 0x1E)
    std::uint64_t next_vblank_us{16667};
    std::uint64_t transient_count{};
    std::uint64_t transient_stacks_allocated{};
    std::uint64_t max_virtual_us{20'000'000};
    std::map<std::string, std::uint64_t> site_first_time;
    std::vector<std::string> callback_log;
    std::map<std::uint32_t, std::map<std::string, std::map<std::uint32_t, std::uint32_t>>> pc_samples; // 5 s window -> thread -> pc -> samples
    std::map<std::uint32_t, std::map<std::string, std::uint64_t>> window_calls;                        // 5 s window -> import -> calls
    struct Press { std::uint32_t mask{}; std::uint64_t start_us{}, duration_us{}; std::string name; };
    std::vector<Press> presses;
    std::vector<type0::Uid> transient_ids;
    std::map<type0::Uid, std::uint32_t> transient_a2;
    std::map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> callbacks; // cbid -> (function, argument)
    std::uint32_t next_cb{0x2000};
    std::vector<std::uint32_t> peeks;                          // handler threads whose stacks can be reused
    struct GeDump { std::uint32_t id{}, words{}; std::vector<std::uint32_t> data; };
    std::vector<GeDump> ge_dumps; // argument blocks copied at sceKernelStartThread
    std::vector<std::string> io_log;
    std::uint32_t next_uid{0x1000};
    std::uint32_t heap{kHeapStart};
    std::uint64_t clock_us{1'000'000};
    std::uint32_t current_thread{0};
    std::uint64_t call_seq{0};
    std::map<std::string, std::uint64_t> counts;
    std::vector<std::string> first_seen_order;
    std::set<std::string> seen;
    std::map<std::string, std::uint32_t> site_counts; // name@ra -> calls
    std::vector<std::string> invented; // behaviours the fake kernel made up
    std::set<std::string> invented_set;
    std::vector<std::string> notes;
    std::ofstream trace;
    std::uint64_t trace_lines{};
    bool thread_stuck{};
    std::string stuck_reason;
};

World g;
std::unique_ptr<type0::GeSoftRenderer> g_render;
std::map<std::uint32_t, std::string> g_shots; // frame index -> PNG path
std::unique_ptr<type0::DiscImage> g_iso;

void dummy_function(Runtime &, AllegrexContext &) {}

std::string lower(std::string s) {
    for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string hex(std::uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

// Returns a short printable ASCII string at address, or empty if it does not look like one.
std::string peek_string(std::uint32_t addr) {
    if (addr < 0x08000000u || addr >= 0x0A000000u || !g.rt->memory().contains(addr, 4)) return {};
    std::string s;
    for (std::uint32_t i = 0; i < 64; ++i) {
        if (!g.rt->memory().contains(addr + i, 1)) return {};
        const std::uint8_t c = g.rt->memory().load8(addr + i);
        if (c == 0) return s.size() >= 3 ? s : std::string{};
        if (c == '\n' || c == '\t') {
            s += c == '\n' ? "\\n" : "\\t";
            continue;
        }
        if (c < 0x20 || c > 0x7E) return {};
        s.push_back(static_cast<char>(c));
    }
    return s + "...";
}

std::uint32_t alloc(std::uint32_t size, std::uint32_t align = 0x100u) {
    g.heap = (g.heap + align - 1u) & ~(align - 1u);
    if (g.heap + size > kHeapEnd) return 0;
    const std::uint32_t a = g.heap;
    g.heap += size;
    return a;
}

std::string read_cstring(std::uint32_t addr) {
    std::string s;
    for (std::uint32_t i = 0; i < 256 && g.rt->memory().contains(addr + i, 1); ++i) {
        const char c = static_cast<char>(g.rt->memory().load8(addr + i));
        if (c == 0) break;
        s.push_back(c);
    }
    return s;
}

void runtime_store(std::uint32_t addr, std::uint32_t value) { g.rt->memory().store32(addr, value); }

void invent(const std::string &what) {
    if (g.invented_set.insert(what).second) g.invented.push_back(what);
}

bool starts_with(const std::string &s, const char *p) { return s.rfind(p, 0) == 0; }

// Starts a short-lived thread at the highest priority that runs a guest callback/interrupt handler to completion.
void run_transient(const std::string &name, std::uint32_t entry, std::uint32_t a0, std::uint32_t a1, std::uint32_t a2 = 0) {
    const type0::Uid id = g.sched.create_thread(name, entry, 0, 0x4000u);
    std::uint32_t stack = 0;
    for (const type0::Uid old : g.transient_ids) { // reuse the stack of a finished handler thread
        const auto *t = g.sched.thread(old);
        if (t != nullptr && t->state == type0::ThreadState::Dead && g.stack_base[old] != 0) {
            stack = g.stack_base[old];
            g.stack_base[old] = 0;
            break;
        }
    }
    if (stack == 0) ++g.transient_stacks_allocated;
    g.stack_base[id] = stack != 0 ? stack : alloc(0x4000u);
    if (g.stack_base[id] == 0) throw std::runtime_error("out of memory for a handler thread stack");
    g.transient_ids.push_back(id);
    (void)g.sched.start_thread(id, a0, a1);
    g.transient_a2[id] = a2;
    ++g.transient_count;
    if (g.transient_ids.size() > 64) {
        g.transient_ids.erase(std::remove_if(g.transient_ids.begin(), g.transient_ids.end(), [](type0::Uid u) { return g.stack_base[u] == 0; }), g.transient_ids.end());
    }
    if (g.callback_log.size() < 60) g.callback_log.push_back(name + " entry=" + hex(entry) + " a0=" + hex(a0) + " a1=" + hex(a1) + " t=" + std::to_string(g.sched.now()) + "us");
}

// Scans a GE command list in guest memory: words from `list` up to `end` (or the END command when end==0).
// Command word layout used: top 8 bits = command number, low 24 bits = parameter.
void ge_capture(std::uint32_t list, std::uint32_t stall, std::uint32_t id, bool update) {
    auto &st = g.ge_lists[id];
    if (!update) {
        st.start = list;
        st.cur = type0::GeAnalyzer::Cursor{list, false};
    }
    auto &m = g.rt->memory();
    type0::GeAnalyzer::Read32 r32 = [&](std::uint32_t a) -> std::optional<std::uint32_t> {
        if (!m.contains(a, 4)) return std::nullopt;
        return m.load32(a);
    };
    type0::GeAnalyzer::ReadBytes rb = [&](std::uint32_t a, std::uint8_t *dst, std::size_t n) {
        if (!m.contains(a, static_cast<std::uint32_t>(n))) return false;
        for (std::size_t i = 0; i < n; ++i) dst[i] = m.load8(a + static_cast<std::uint32_t>(i));
        return true;
    };
    std::vector<type0::GeAnalyzer::Trigger> triggers;
    std::vector<std::uint32_t> rec;
    const std::uint32_t words = g.ge.run(r32, rb, st.cur, stall, g.sched.now(), triggers, &rec);
    g.ge_total_words += words;
    if (g.ge_events.size() < 60) {
        std::map<std::uint32_t, std::uint32_t> hist;
        for (std::uint32_t w : rec) ++hist[w >> 24];
        std::vector<std::pair<std::uint32_t, std::uint32_t>> top(hist.begin(), hist.end());
        std::sort(top.begin(), top.end(), [](auto &x, auto &y) { return x.second > y.second; });
        std::string t;
        for (std::size_t i = 0; i < top.size() && i < 10; ++i) {
            char b[40];
            std::snprintf(b, sizeof b, "%02X:%u ", top[i].first, top[i].second);
            t += b;
        }
        g.ge_events.push_back({list, stall, id, words, update, t});
    } else {
        ++g.ge_events_not_listed;
    }
    if (words >= 90 && g.ge_dumps.size() < 3) {
        World::GeDump d;
        d.id = id;
        d.words = words;
        d.data = rec;
        g.ge_dumps.push_back(d);
    }
    // Deliver GE callbacks: only for lists that were enqueued with a valid callback id.
    if (st.cbid < g.ge_callbacks.size()) {
        const auto &cb = g.ge_callbacks[st.cbid];
        for (const auto &tr : triggers) {
            if (tr.op == 0x0F && cb.finish_func != 0) run_transient("GE finish callback", cb.finish_func, tr.param & 0xFFFFu, cb.finish_arg);
            if (tr.op == 0x0E && cb.signal_func != 0) run_transient("GE signal callback", cb.signal_func, tr.param & 0xFFFFu, cb.signal_arg);
        }
    }
}

// The fake kernel. Returns true when the call was handled specially.
void fake_kernel(const ImportInfo &imp, AllegrexContext &ctx, std::uint32_t stub_pc) {
    const std::string &n = imp.name;
    auto &r = ctx.gpr;
    auto ret = [&](std::uint32_t v) { ctx.set_gpr(2, v); };
    ret(0);

    if (imp.library == "ThreadManForUser" && imp.nid == 0xD8199E4Cu) {
        // Unnamed import. The game calls it right after creating its pool and then prints
        // "name: size: blocksize: totalblocknum: freeblocknum:", so it is treated as a pool status query.
        // The struct layout below is an ASSUMPTION; the game's own print shows whether it fits.
        auto it = g.fpls.find(r[4]);
        if (it != g.fpls.end() && r[5] != 0) {
            const std::uint32_t out = r[5];
            auto &m = g.rt->memory();
            m.store32(out + 0, 56u);
            const std::string &nm = g.fpl_names[r[4]];
            for (std::uint32_t i = 0; i < 32; ++i) m.store8(out + 4 + i, i < nm.size() ? static_cast<std::uint8_t>(nm[i]) : 0u);
            m.store32(out + 36, 0u);
            m.store32(out + 40, it->second.first);
            m.store32(out + 44, it->second.second);
            m.store32(out + 48, it->second.second - static_cast<std::uint32_t>(1));
            m.store32(out + 52, 0u);
            g.trace << "    [fake kernel] filled pool status at " << hex(out) << " size@0=" << m.load32(out) << " blocksize@40=" << hex(m.load32(out + 40)) << " blocks@44=" << m.load32(out + 44) << " free@48=" << m.load32(out + 48) << "\n";
        } else {
            g.trace << "    [fake kernel] pool status call NOT filled (uid " << hex(r[4]) << " known=" << (it != g.fpls.end()) << " out=" << hex(r[5]) << ")\n";
        }
        invent("ThreadManForUser:0xD8199E4C: treated as a pool status query with an assumed struct layout (size, name[32], attr, blockSize, numBlocks, freeBlocks, waiters)");
    } else if (imp.library == "ThreadManForUser" && imp.nid == 0x19CFF145u) {
        // Unnamed import, treated as lightweight-mutex creation (args: work area, name, attributes, initial count).
        // ASSUMPTION: attribute bit 0x200 means "recursive".
        const type0::Uid id = g.sched.create_mutex(peek_string(r[5]), (r[6] & 0x200u) != 0);
        g.lwmutex_by_workarea[r[4]] = id;
        if (r[7] != 0) (void)g.sched.mutex_lock(id, static_cast<std::int32_t>(r[7]), std::nullopt);
        invent("ThreadManForUser:0x19CFF145 treated as lightweight-mutex create (work area, name, attr, count); attr bit 0x200 assumed recursive; NOT verified");
    } else if (imp.library == "Kernel_Library" && imp.nid == 0x1FC64E09u) {
        // Unnamed import, treated as lightweight-mutex lock (work area, count, timeout pointer).
        auto it = g.lwmutex_by_workarea.find(r[4]);
        if (it != g.lwmutex_by_workarea.end()) {
            std::optional<std::uint64_t> timeout;
            if (r[6] != 0) timeout = g.rt->memory().load32(r[6]);
            const auto res = g.sched.mutex_lock(it->second, static_cast<std::int32_t>(r[5] ? r[5] : 1u), timeout);
            g.blocked = res.blocked;
            ret(static_cast<std::uint32_t>(res.value));
        }
        invent("Kernel_Library:0x1FC64E09 treated as lightweight-mutex lock (work area, count, timeout ptr); NOT verified");
    } else if (imp.library == "Kernel_Library" && imp.nid == 0x15B6446Bu) {
        auto it = g.lwmutex_by_workarea.find(r[4]);
        if (it != g.lwmutex_by_workarea.end()) ret(static_cast<std::uint32_t>(g.sched.mutex_unlock(it->second, static_cast<std::int32_t>(r[5] ? r[5] : 1u))));
        invent("Kernel_Library:0x15B6446B treated as lightweight-mutex unlock (work area, count); NOT verified");
    } else if (n == "sceKernelCreateEventFlag") {
        ret(g.sched.create_event_flag(peek_string(r[4]), r[6]));
    } else if (n == "sceKernelDeleteEventFlag") {
        ret(static_cast<std::uint32_t>(g.sched.delete_event_flag(r[4])));
    } else if (n == "sceKernelSetEventFlag") {
        ret(static_cast<std::uint32_t>(g.sched.set_event_flag(r[4], r[5])));
    } else if (n == "sceKernelClearEventFlag") {
        ret(static_cast<std::uint32_t>(g.sched.clear_event_flag(r[4], r[5])));
    } else if (n == "sceKernelPollEventFlag") {
        std::uint32_t pattern = 0;
        const std::int32_t res = g.sched.event_poll(r[4], r[5], r[6], &pattern);
        if (r[7] != 0) g.rt->memory().store32(r[7], pattern);
        ret(static_cast<std::uint32_t>(res));
    } else if (n == "sceKernelWaitEventFlag" || n == "sceKernelWaitEventFlagCB") {
        std::optional<std::uint64_t> timeout;
        if (r[8] != 0) timeout = g.rt->memory().load32(r[8]);
        const auto res = g.sched.event_wait(r[4], r[5], r[6], timeout);
        g.blocked = res.blocked;
        if (res.blocked) {
            if (r[7] != 0) g.pending_event_out[g.sched.thread(g.current_thread) ? g.current_thread : 0] = r[7];
        } else if (r[7] != 0) {
            g.rt->memory().store32(r[7], g.sched.take_event_pattern(g.current_thread));
        }
        ret(static_cast<std::uint32_t>(res.value));
        invent("event flags: wait mode bits assumed 0x01 any, 0x10 clear all, 0x20 clear waited bits; the pattern is written to the out pointer when the wait ends");
    } else if (n == "sceKernelCreateCallback") {
        const std::uint32_t cbid = g.next_cb++;
        g.callbacks[cbid] = {r[5], r[6]};
        ret(cbid);
        invent("sceKernelCreateCallback: returns an id; the callback function is run only when a delivery is triggered below (UMD and memory-stick callbacks); other callbacks never run");
    } else if (n == "sceUmdRegisterUMDCallBack") {
        auto it = g.callbacks.find(r[4]);
        if (it != g.callbacks.end()) {
            // The game's callback (0x0885CE5C) tests the status argument for bit 2 (present), 0x20 (ready) and 0x10 (inited)
            // and then sets its "ready" flag. 0x32 = 0x02 | 0x10 | 0x20, the same value the fake drive status already reports.
            run_transient("UMD callback", it->second.first, 1u, 0x32u, it->second.second);
        }
        ret(0);
        invent("sceUmdRegisterUMDCallBack: the callback is run once with drive status 0x32 (present, inited, ready); the real kernel's argument order and timing are NOT verified, the status bits are taken from the game's own callback code");
    } else if (n == "sceMpegQueryMemSize") {
        ret(0x10000u);
        invent("sceMpegQueryMemSize: returns 0x10000 (value from memory of the PSP movie library, NOT verified; it only needs to be non-zero for the game's allocation to succeed)");
    } else if (n == "sceMpegRingbufferQueryMemSize") {
        ret(r[4] * 2104u);
        invent("sceMpegRingbufferQueryMemSize: packets x 2104 bytes (2048 data + 56 header; from memory, NOT verified)");
    } else if (n == "sceMpegQueryAtracEsSize") {
        if (r[5] != 0) g.rt->memory().store32(r[5], 2112u);
        if (r[6] != 0) g.rt->memory().store32(r[6], 8192u);
        ret(0);
        invent("sceMpegQueryAtracEsSize: writes 2112 and 8192 (audio elementary stream and output sizes, from memory, NOT verified)");
    } else if (n == "sceMpegCreate") {
        if (r[4] != 0) g.rt->memory().store32(r[4], r[5]); // *mpeg = data pointer (assumed handle)
        ret(0);
        invent("sceMpegCreate: stores the work-area pointer as the movie handle; nothing is actually decoded");
    } else if (n == "sceMpegMallocAvcEsBuf") {
        ret(1);
        invent("sceMpegMallocAvcEsBuf: returns the non-zero handle 1");
    } else if (n == "sceKernelCreateThread") {
        const std::uint32_t stack_size = r[7] ? r[7] : 0x4000u;
        const type0::Uid id = g.sched.create_thread(peek_string(r[4]), r[5], static_cast<int>(r[6]), stack_size);
        g.stack_base[id] = alloc(stack_size);
        invent("sceKernelCreateThread: stack comes from a private heap; thread ids are scheduler ids (not PSP uid values)");
        ret(id);
    } else if (n == "sceKernelStartThread") {
        // The kernel copies the argument block at start time (the game passes a pointer into its own stack).
        std::vector<std::uint8_t> block;
        for (std::uint32_t i = 0; i < r[5] && i < 0x1000u && g.rt->memory().contains(r[6] + i, 1); ++i) block.push_back(g.rt->memory().load8(r[6] + i));
        const std::int32_t res = g.sched.start_thread(r[4], r[5], r[6]);
        if (res == type0::kOk) g.start_args[r[4]] = block;
        invent("sceKernelStartThread: the argument block is copied onto the new thread's stack at start time (as the PSP kernel does)");
        ret(static_cast<std::uint32_t>(res));
    } else if (n == "sceKernelExitThread" || n == "sceKernelExitDeleteThread") {
        g.sched.exit_running(static_cast<std::int32_t>(r[4]));
        g.thread_ended = true;
    } else if (n == "sceKernelGetThreadId") {
        ret(g.sched.running().value_or(0));
    } else if (n == "sceKernelDelayThread" || n == "sceKernelDelayThreadCB") {
        const auto res = g.sched.delay(r[4]);
        g.blocked = res.blocked;
        invent("scheduler: delays use virtual time driven by an assumed 250 interpreted instructions per microsecond; the *CB variants do not run callbacks");
    } else if (n == "sceDisplayWaitVblankStart" || n == "sceDisplayWaitVblankStartCB" ||
               (imp.library == "sceDisplay" && (imp.nid == 0x984C27E7u || imp.nid == 0x46F186C3u))) {
        // Blocks until the next vertical blank. ASSUMED: 60 Hz, period 16,667 us. The two unnamed NIDs are treated as
        // WaitVblankStart / WaitVblankStartCB because they are called once per frame with no arguments (unverified).
        const std::uint64_t period = 16667;
        const std::uint64_t now = g.sched.now();
        const auto res = g.sched.delay((now / period + 1) * period - now);
        g.blocked = res.blocked;
        invent("sceDisplay:0x984C27E7 and 0x46F186C3 treated as wait-for-vblank at an assumed 60 Hz (period 16,667 us); NOT verified");
    } else if (n == "sceGeSetCallback") {
        World::GeCb cb;
        auto &m = g.rt->memory();
        if (r[4] != 0 && m.contains(r[4], 16)) {
            cb.signal_func = m.load32(r[4]);
            cb.signal_arg = m.load32(r[4] + 4);
            cb.finish_func = m.load32(r[4] + 8);
            cb.finish_arg = m.load32(r[4] + 12);
        }
        g.ge_callbacks.push_back(cb);
        ret(static_cast<std::uint32_t>(g.ge_callbacks.size() - 1));
        invent("sceGeSetCallback: callback struct assumed to be {signal func, signal arg, finish func, finish arg}; the returned id is an index");
    } else if (n == "sceGeUnsetCallback") {
        if (r[4] < g.ge_callbacks.size()) g.ge_callbacks[r[4]] = World::GeCb{};
    } else if (n == "sceGeListEnQueue" || n == "sceGeListEnQueueHead") {
        const std::uint32_t id = g.next_ge_list++;
        g.ge_list_stall[id] = r[4];
        g.ge_lists[id].cbid = r[6];
        ge_capture(r[4], r[5], id, false);
        ret(id);
        invent("sceGe*: command lists are captured (counted) but never drawn; syncs return at once; FINISH and SIGNAL commands run the registered guest callbacks as short high-priority threads (argument roles assumed: command parameter, callback argument)");
    } else if (n == "sceKernelRegisterSubIntrHandler") {
        if (r[4] == 0x1E) g.vblank_handlers[r[5]] = World::SubIntr{r[6], r[7], false};
        ret(0);
        invent("interrupt 0x1E is treated as the vertical-blank interrupt: its registered handlers run once per 60 Hz refresh (handler args assumed: handler number, argument); NOT verified");
    } else if (n == "sceKernelEnableSubIntr") {
        if (r[4] == 0x1E) {
            auto it = g.vblank_handlers.find(r[5]);
            if (it != g.vblank_handlers.end()) it->second.enabled = true;
        }
        ret(0);
    } else if (n == "sceKernelReleaseSubIntrHandler") {
        if (r[4] == 0x1E) g.vblank_handlers.erase(r[5]);
        ret(0);
    } else if (n == "sceGeListUpdateStallAddr") {
        auto it = g.ge_list_stall.find(r[4]);
        if (it != g.ge_list_stall.end()) ge_capture(it->second, r[5], r[4], true);
    } else if (n == "sceCtrlReadBufferPositive" || n == "sceCtrlPeekBufferPositive") {
        if (r[4] != 0) {
            auto &m = g.rt->memory();
            m.store32(r[4] + 0, static_cast<std::uint32_t>(g.sched.now()));
            std::uint32_t buttons = 0;
            for (const auto &pr : g.presses) {
                if (g.sched.now() >= pr.start_us && g.sched.now() < pr.start_us + pr.duration_us) buttons |= pr.mask;
            }
            m.store32(r[4] + 4, buttons);
            m.store8(r[4] + 8, 0x80u);          // analog stick centred
            m.store8(r[4] + 9, 0x80u);
            for (std::uint32_t i = 10; i < 16; ++i) m.store8(r[4] + i, 0u);
        }
        ret(1);
        invent("controller: neutral unless a scripted --press is active; button bit values (START 0x8, CROSS 0x4000, ...) are from memory and unverified; 16-byte SceCtrlData layout assumed");
    } else if (imp.library == "sceAudio" && imp.nid == 0x2D53F36Eu) {
        // Unnamed import. The mixer thread calls it once per 512-sample mix buffer (the buffers are 0x800 bytes
        // apart and the game's SAS grain is 0x200 samples), so it is treated as a blocking audio output that
        // returns when the buffer has played: 512 samples at an ASSUMED 44100 Hz = 11610 microseconds.
        const auto res = g.sched.delay(11610);
        g.blocked = res.blocked;
        invent("sceAudio:0x2D53F36E: treated as a blocking audio output that takes 512 samples / 44100 Hz = 11,610 us (inferred from buffer spacing and the SAS grain; NOT verified)");
    } else if (n == "sceKernelSleepThread" || n == "sceKernelSleepThreadCB") {
        const auto res = g.sched.sleep();
        g.blocked = res.blocked;
        ret(static_cast<std::uint32_t>(res.value));
    } else if (n == "sceKernelWakeupThread") {
        ret(static_cast<std::uint32_t>(g.sched.wakeup(r[4])));
    } else if (n == "sceKernelCreateSema") {
        ret(g.sched.create_sema(peek_string(r[4]), static_cast<std::int32_t>(r[6]), static_cast<std::int32_t>(r[7])));
    } else if (n == "sceKernelDeleteSema") {
        ret(static_cast<std::uint32_t>(g.sched.delete_sema(r[4])));
    } else if (n == "sceKernelSignalSema") {
        ret(static_cast<std::uint32_t>(g.sched.sema_signal(r[4], static_cast<std::int32_t>(r[5]))));
    } else if (n == "sceKernelPollSema") {
        ret(static_cast<std::uint32_t>(g.sched.sema_poll(r[4], static_cast<std::int32_t>(r[5]))));
    } else if (n == "sceKernelWaitSema" || n == "sceKernelWaitSemaCB" || (imp.library == "ThreadManForUser" && imp.nid == 0x6D212BACu)) {
        if (imp.nid == 0x6D212BACu) invent("ThreadManForUser:0x6D212BAC treated as a semaphore wait (id, count, timeout pointer): the arguments match and the game pairs it with sceKernelSignalSema; identification NOT verified");
        std::optional<std::uint64_t> timeout;
        if (r[6] != 0) timeout = g.rt->memory().load32(r[6]);
        const auto res = g.sched.sema_wait(r[4], static_cast<std::int32_t>(r[5]), timeout);
        g.blocked = res.blocked;
        ret(static_cast<std::uint32_t>(res.value));
    } else if (starts_with(n, "sceKernelCreate") && n != "sceKernelCreateFpl" && n != "sceKernelCreateSema" && n != "sceKernelCreateEventFlag") {
        ret(g.next_uid++);
        invent("sceKernelCreate* objects (semaphores, event flags, mutexes, ...): return a fresh nonzero id");
    } else if (n == "sceKernelAllocPartitionMemory") {
        const std::uint32_t size = r[7];
        const std::uint32_t addr = alloc(size ? size : 0x100u, 0x100u);
        const std::uint32_t uid = g.next_uid++;
        g.blocks[uid] = {addr, size};
        invent("sceKernelAllocPartitionMemory: serves blocks from a private heap (ignores partition and type)");
        ret(addr ? uid : 0x80020190u);
    } else if (n == "sceKernelCreateFpl") {
        const std::uint32_t uid = g.next_uid++;
        g.fpls[uid] = {r[7], r[8]}; // a3 = block size, t0 = block count
        g.fpl_names[uid] = peek_string(r[4]);
        g.fpl_free[uid] = {};
        invent("sceKernelCreateFpl/AllocateFpl: blocks come from a private heap; argument roles assumed (a3 = block size, t0 = count)");
        ret(uid);
    } else if (n == "sceKernelAllocateFpl" || n == "sceKernelTryAllocateFpl") {
        auto it = g.fpls.find(r[4]);
        std::uint32_t addr = 0;
        if (it != g.fpls.end()) addr = alloc(it->second.first, 0x100u);
        if (addr != 0 && r[5] != 0) runtime_store(r[5], addr);
        ret(addr ? 0u : 0x800201A0u);
    } else if (n == "sceKernelGetBlockHeadAddr") {
        auto it = g.blocks.find(r[4]);
        ret(it == g.blocks.end() ? 0u : it->second.first);
    } else if (n == "sceKernelTotalFreeMemSize" || n == "sceKernelMaxFreeMemSize") {
        ret(0x01000000u);
        invent("sceKernelTotalFreeMemSize/MaxFreeMemSize: report 16 MiB free (made up)");
    } else if (n == "sceKernelGetSystemTimeLow" || n == "sceKernelLibcClock" || n == "sceKernelLibcTime") {
        ret(static_cast<std::uint32_t>(1'000'000u + g.sched.now()));
        invent("time functions: report scheduler virtual time plus one second");
    } else if (n == "sceKernelGetSystemTimeWide" || n == "sceRtcGetCurrentTick") {
        const std::uint64_t t = 1'000'000ull + g.sched.now();
        ret(static_cast<std::uint32_t>(t));
        ctx.set_gpr(3, static_cast<std::uint32_t>(t >> 32));
    } else if (starts_with(n, "sceKernelWait") || starts_with(n, "sceKernelSleep") || starts_with(n, "sceKernelReceive") ||
               starts_with(n, "sceKernelLockMutex") || starts_with(n, "sceKernelLockLwMutex")) {
        // A real kernel would block; the fake one returns success and counts repeats per call site.
        invent("blocking calls (Wait*/Sleep*/Receive*/Lock*): return success immediately instead of blocking");
    } else if (g_iso && (n == "sceIoGetstat" || n == "sceIoOpen" || n == "sceIoRead" || n == "sceIoLseek" ||
                         n == "sceIoLseek32" || n == "sceIoClose")) {
        auto &m = g.rt->memory();
        char line[400];
        if (n == "sceIoGetstat" || n == "sceIoOpen") {
            const std::string path = read_cstring(r[4]);
            const std::string low = lower(path);
            const bool raw = low == "umd0:" || low == "umd1:";
            auto file = raw ? std::optional<type0::DiscFile>{} : g_iso->find(path);
            if (!raw && (!file || file->directory)) {
                std::snprintf(line, sizeof line, "%s(\"%s\") -> not found", n.c_str(), path.c_str());
                g.io_log.push_back(line);
                ret(0x80010002u);
            } else if (n == "sceIoOpen") {
                const std::uint32_t fd = g.next_fd++;
                g.iso_fds[fd] = World::IsoFd{raw, file ? *file : type0::DiscFile{}, 0};
                std::snprintf(line, sizeof line, "sceIoOpen(\"%s\", flags=%s) -> fd %u%s", path.c_str(), hex(r[5]).c_str(), fd, raw ? " (raw device)" : "");
                g.io_log.push_back(line);
                ret(fd);
            } else {
                for (std::uint32_t i = 0; i < 0x58; i += 4) m.store32(r[5] + i, 0u);
                m.store32(r[5] + 0, 0x2000u);                                  // ASSUMED regular-file mode bit
                m.store32(r[5] + 8, static_cast<std::uint32_t>(file->size));    // ASSUMED 64-bit size at +8
                m.store32(r[5] + 12, static_cast<std::uint32_t>(file->size >> 32));
                m.store32(r[5] + 0x40, file->lba);                              // ASSUMED start sector in the first private word
                std::snprintf(line, sizeof line, "sceIoGetstat(\"%s\") -> size %llu, start sector %u", path.c_str(),
                    static_cast<unsigned long long>(file->size), file->lba);
                g.io_log.push_back(line);
                ret(0);
            }
        } else {
            auto it = g.iso_fds.find(r[4]);
            if (it == g.iso_fds.end()) {
                ret(0x80010009u);
            } else if (n == "sceIoClose") {
                g.iso_fds.erase(it);
            } else if (n == "sceIoLseek" || n == "sceIoLseek32") {
                std::int64_t off;
                std::uint32_t whence;
                if (n == "sceIoLseek") {
                    off = static_cast<std::int64_t>((static_cast<std::uint64_t>(r[7]) << 32) | r[6]);
                    whence = r[8];
                } else {
                    off = static_cast<std::int32_t>(r[5]);
                    whence = r[6];
                }
                const std::int64_t size = it->second.raw ? 0 : static_cast<std::int64_t>(it->second.file.size);
                const std::int64_t base = whence == 0 ? 0 : (whence == 1 ? static_cast<std::int64_t>(it->second.pos) : size);
                it->second.pos = static_cast<std::uint64_t>(base + off);
                ret(static_cast<std::uint32_t>(it->second.pos));
                ctx.set_gpr(3, static_cast<std::uint32_t>(it->second.pos >> 32));
                if (g.io_log.size() < 400) {
                    std::snprintf(line, sizeof line, "%s(fd %u%s, off %lld, whence %u) -> pos %llu", n.c_str(), r[4], it->second.raw ? " raw" : "",
                        static_cast<long long>(off), whence, static_cast<unsigned long long>(it->second.pos));
                    g.io_log.push_back(line);
                }
            } else { // sceIoRead
                std::uint32_t result = 0;
                if (it->second.raw) {
                    // ASSUMED: raw device positions and counts are in 2048-byte sectors; the result is the sector count.
                    const std::uint32_t count = std::min<std::uint32_t>(r[6], 4096u);
                    std::vector<std::uint8_t> buf(static_cast<std::size_t>(count) * type0::kSectorSize);
                    const std::uint32_t done = g_iso->read_sectors(it->second.pos, count, buf.data());
                    for (std::size_t i = 0; i < static_cast<std::size_t>(done) * type0::kSectorSize; ++i) m.store8(r[5] + static_cast<std::uint32_t>(i), buf[i]);
                    it->second.pos += done;
                    result = done;
                    if (g.io_log.size() < 400) {
                        std::snprintf(line, sizeof line, "sceIoRead(raw, sector %llu, count %u) -> %u sectors", static_cast<unsigned long long>(it->second.pos - done), r[6], done);
                        g.io_log.push_back(line);
                    }
                } else {
                    const std::uint32_t want = std::min<std::uint32_t>(r[6], 32u << 20);
                    std::vector<std::uint8_t> buf(want);
                    const std::size_t got = g_iso->read_file(it->second.file, it->second.pos, buf.data(), want);
                    for (std::size_t i = 0; i < got; ++i) m.store8(r[5] + static_cast<std::uint32_t>(i), buf[i]);
                    it->second.pos += got;
                    result = static_cast<std::uint32_t>(got);
                    if (g.io_log.size() < 400) {
                        std::snprintf(line, sizeof line, "sceIoRead(%s, offset %llu, size %u) -> %zu bytes", it->second.file.path.c_str(),
                            static_cast<unsigned long long>(it->second.pos - got), r[6], got);
                        g.io_log.push_back(line);
                    }
                }
                ret(result);
            }
        }
        invent("real ISO mode: file lookups, reads and raw sector reads come from the supplied ISO; the stat struct layout, 64-bit seek layout and raw-device sector units are ASSUMED (see BOOT_TRACE.md)");
    } else if (n == "sceIoGetstat" || n == "sceIoOpen") {
        const std::string path = read_cstring(r[4]);
        auto it = g.disc.find(lower(path));
        char line[400];
        if (it == g.disc.end()) {
            std::snprintf(line, sizeof line, "%s(\"%s\") -> not found", n.c_str(), path.c_str());
            g.io_log.push_back(line);
            ret(0x80010002u);
        } else if (n == "sceIoOpen") {
            const std::uint32_t fd = g.next_fd++;
            g.fds[fd] = {it->first, 0};
            std::snprintf(line, sizeof line, "sceIoOpen(\"%s\", flags=%s) -> fd %u", path.c_str(), hex(r[5]).c_str(), fd);
            g.io_log.push_back(line);
            ret(fd);
        } else {
            auto &m = g.rt->memory();
            for (std::uint32_t i = 0; i < 0x58; i += 4) m.store32(r[5] + i, 0u);
            m.store32(r[5] + 0, 0x2000u); // ASSUMED: regular-file mode bit
            m.store32(r[5] + 8, static_cast<std::uint32_t>(it->second.size));
            m.store32(r[5] + 12, static_cast<std::uint32_t>(it->second.size >> 32));
            m.store32(r[5] + 0x40, it->second.lba); // ASSUMED: first private word of the stat struct = start sector of the file on the disc
            std::snprintf(line, sizeof line, "sceIoGetstat(\"%s\") -> size %llu", path.c_str(),
                static_cast<unsigned long long>(it->second.size));
            g.io_log.push_back(line);
            ret(0);
        }
        invent("umd0:/umd1: raw device opens succeed; reads are not served (trace halts at the first one). yellow.pkg reports placeholder start sector 0x12345 and yellow.fsd 0x100 in the stat struct (assumed layout: first private word at +0x40)");
        invent("disc0: virtual disc: only yellow.fsd (real bytes) and yellow.pkg (size only, no data) exist; Getstat fills mode=0x2000 (assumed) and the 64-bit size at +8 (assumed layout)");
    } else if (n == "sceIoClose") {
        g.fds.erase(r[4]);
    } else if (n == "sceIoLseek" || n == "sceIoLseek32") {
        auto it = g.fds.find(r[4]);
        if (it == g.fds.end()) {
            ret(0x80010009u);
        } else {
            std::int64_t off;
            std::uint32_t whence;
            if (n == "sceIoLseek") { // ASSUMED o32 layout: 64-bit offset in a2:a3, whence in t0
                off = static_cast<std::int64_t>((static_cast<std::uint64_t>(r[7]) << 32) | r[6]);
                whence = r[8];
            } else {
                off = static_cast<std::int32_t>(r[5]);
                whence = r[6];
            }
            const std::int64_t size = static_cast<std::int64_t>(g.disc[it->second.key].size);
            std::int64_t base = whence == 0 ? 0 : (whence == 1 ? static_cast<std::int64_t>(it->second.pos) : size);
            it->second.pos = static_cast<std::uint64_t>(base + off);
            ret(static_cast<std::uint32_t>(it->second.pos));
            ctx.set_gpr(3, static_cast<std::uint32_t>(it->second.pos >> 32));
            char line[200];
            std::snprintf(line, sizeof line, "%s(fd %u, off %lld, whence %u) -> pos %llu", n.c_str(), r[4],
                static_cast<long long>(off), whence, static_cast<unsigned long long>(it->second.pos));
            g.io_log.push_back(line);
        }
        invent("sceIoLseek: 64-bit offset assumed in a2:a3 with whence in t0 (o32 convention); result in v0:v1");
    } else if (n == "sceIoRead") {
        auto it = g.fds.find(r[4]);
        if (it == g.fds.end()) {
            ret(0x80010009u);
        } else {
            auto &f = g.disc[it->second.key];
            const std::uint64_t want = r[6];
            const std::uint64_t avail = it->second.pos >= f.size ? 0 : f.size - it->second.pos;
            const std::uint32_t got = static_cast<std::uint32_t>(std::min(want, avail));
            char line[300];
            std::snprintf(line, sizeof line, "sceIoRead(%s, offset %llu, size %u)%s", f.path.c_str(),
                static_cast<unsigned long long>(it->second.pos), r[6], f.have_data ? "" : " -> NO DATA AVAILABLE, trace halted");
            g.io_log.push_back(line);
            if (!f.have_data) {
                g.halt = true;
                g.notes.push_back(std::string("halt: game read ") + f.path + " at offset " + std::to_string(it->second.pos) +
                    " size " + std::to_string(r[6]) + " but that file's data is not available here");
            } else {
                for (std::uint32_t i = 0; i < got; ++i) g.rt->memory().store8(r[5] + i, f.data[it->second.pos + i]);
                it->second.pos += got;
                ret(got);
            }
        }
    } else if (n == "sceIoDevctl") {
        // sceIoDevctl(device, command, input, input size, output, output size): output is the 5th argument (t0).
        const std::string dev = read_cstring(r[4]);
        char line[300];
        std::snprintf(line, sizeof line, "sceIoDevctl(\"%s\", cmd=0x%08X, in=%s len=%u, out=%s len=%u)", dev.c_str(), r[5], hex(r[6]).c_str(), r[7], hex(r[8]).c_str(), r[9]);
        if (g.io_log.size() < 400) g.io_log.push_back(line);
        if (r[5] == 0x02415821u && r[6] != 0 && r[7] >= 4) {
            auto it = g.callbacks.find(g.rt->memory().load32(r[6]));
            if (it != g.callbacks.end()) {
                // The memory-stick callback (0x088090F0) needs a non-zero argument and tests status bit 1 (inserted).
                run_transient("memory stick callback", it->second.first, 0u, 1u, it->second.second);
            }
            invent("sceIoDevctl(\"fatms0:\", 0x02415821): registers the callback id in the input; the callback is run once with status 1 (inserted), as its own code expects; command name NOT verified");
        }
        if (r[5] == 0x02425823u && r[8] != 0 && r[9] >= 4) {
            // The game then checks the result is not negative and that the 32-bit value at the output equals 1
            // (code at 0x08841A0C..0x08841A28): 1 is treated as "memory stick inserted".
            g.rt->memory().store32(r[8], 1u);
            invent("sceIoDevctl(\"fatms0:\", 0x02425823): reports a memory stick present (writes 1 to the output); the game's own code tests for exactly that value, but the command's name is not verified");
        }
        ret(0);
    } else if (n == "sceIoDopen") {
        invent("sceIoDopen: always fails with 0x80010002");
        ret(0x80010002u);
    } else if (n == "sceUmdCheckMedium") {
        ret(1);
        invent("sceUmdCheckMedium: reports a disc present");
    } else if (n == "sceUmdGetDriveStat") {
        ret(0x32);
        invent("sceUmdGetDriveStat: returns 0x32 (assumed to mean present, inited and ready; NOT verified)");
    }

    if (ctx.pc == stub_pc) ctx.pc = r[31];
}

std::string describe_args(const AllegrexContext &ctx) {
    std::string s;
    for (int i = 4; i <= 7; ++i) {
        s += hex(ctx.gpr[i]);
        const std::string str = peek_string(ctx.gpr[i]);
        if (!str.empty()) s += "=\"" + str + "\"";
        if (i != 7) s += " ";
    }
    return s;
}

std::uint32_t g_gp = 0;

void diagnose_fault(const AllegrexContext &snapshot, const std::string &label, const std::exception &e, const AllegrexContext &ctx) {
    AllegrexContext replay = snapshot;
    std::string where = "unknown";
    for (std::uint64_t i = 0; i < 6'000'000u; ++i) {
        const std::uint32_t pc = replay.pc;
        try {
            (void)interpret_allegrex(*g.rt, replay, 1u);
        } catch (const std::exception &) {
            const auto d = decode_allegrex(g.rt->memory().load32(pc));
            where = "pc=" + hex(pc) + " " + d.mnemonic + " rs=$" + std::to_string(d.rs) + "(" + hex(replay.gpr[d.rs]) + ") rt=$" +
                std::to_string(d.rt) + "(" + hex(replay.gpr[d.rt]) + ") imm=" + std::to_string(d.immediate);
            break;
        }
        if (replay.pc == kExitAddress || g.stubs.count(replay.pc) != 0) {
            where = "none found before the next import/exit (replay ended at pc=" + hex(replay.pc) + ")";
            break;
        }
    }
    g.notes.push_back(label + ": guest fault: " + e.what() + "; faulting instruction: " + where + "; ctx.pc=" + hex(ctx.pc) +
        " ra=" + hex(ctx.gpr[31]) + " sp=" + hex(ctx.gpr[29]) + "; last import call: " + g.last_import);
}

std::string thread_label(type0::Uid id) {
    const auto *t = g.sched.thread(id);
    return "thread " + hex(id) + (t != nullptr && !t->name.empty() ? " \"" + t->name + "\"" : "");
}

// Handles one import call for the running thread. Returns false when the whole run must stop.
bool handle_import(AllegrexContext &ctx, const std::string &label) {
    const std::uint32_t stub_pc = ctx.pc;
    auto stub = g.stubs.find(stub_pc);
    if (stub == g.stubs.end()) {
        g.notes.push_back(label + ": dispatch to unexpected registered address " + hex(stub_pc));
        return false;
    }
    const ImportInfo &imp = stub->second;
    const std::string display = imp.name.empty() ? imp.library + ":" + hex(imp.nid) : imp.name;
    g.last_import = display + " ra=" + hex(ctx.gpr[31]);
    ++g.call_seq;
    ++g.counts[display];
    ++g.window_calls[static_cast<std::uint32_t>(g.sched.now() / 5'000'000u)][display];
    if (g.seen.insert(display).second) g.first_seen_order.push_back(display);
    if (g.call_seq <= 600 || (g.trace_lines < 20000 && ++g.logged[display] <= 60)) {
        g.trace << "#" << g.call_seq << " t=" << g.sched.now() << "us [" << label << "] " << display << " (" << imp.library << ") "
                << describe_args(ctx) << " ra=" << hex(ctx.gpr[31]) << "\n";
        ++g.trace_lines;
    }
    const std::string site = label + " " + display + "@" + hex(ctx.gpr[31]);
    if (g.site_counts[site] == 0) g.site_first_time[site] = g.sched.now();
    if (++g.site_counts[site] == kStuckThreshold * 5) {
        if (g.sched.now() - g.site_first_time[site] > 2'000'000u) { // the loop is making virtual time pass: a normal periodic loop
            g.site_counts[site] = 0;
            return !g.halt;
        }
        g.stuck_reason = label + ": the same call " + display + " from ra=" + hex(ctx.gpr[31]) + " " + std::to_string(kStuckThreshold * 5) +
            " times with no way forward (spinning?)";
        g.notes.push_back(g.stuck_reason);
        return false;
    }
    g.blocked = false;
    g.thread_ended = false;
    fake_kernel(imp, ctx, stub_pc);
    return !g.halt;
}

constexpr std::uint64_t kInstructionsPerMicrosecond = 250; // ASSUMED CPU speed model for virtual time
constexpr std::uint32_t kSlice = 20'000u;

// Runs all guest threads under the scheduler until nothing can run, the limit is hit, or a halt condition.
std::uint64_t run_all(std::uint64_t limit) {
    std::uint64_t total = 0;
    while (total < limit && !g.halt && !g.rt->stopped()) {
        if (g.sched.now() >= g.max_virtual_us) {
            g.notes.push_back("virtual time limit reached (" + std::to_string(g.max_virtual_us / 1000000) + " s)");
            break;
        }
        // Vertical-blank interrupts: run every enabled handler once per refresh (catching up at most 4 missed ones).
        for (int guard = 0; guard < 4 && g.sched.now() >= g.next_vblank_us; ++guard) {
            for (const auto &[no, h] : g.vblank_handlers) {
                if (h.enabled && h.handler != 0) run_transient("vblank handler", h.handler, no, h.arg);
            }
            g.next_vblank_us += 16667;
        }
        if (g.sched.now() >= g.next_vblank_us) g.next_vblank_us = g.sched.now() + 16667 - (g.sched.now() % 16667);
        const auto cur = g.sched.dispatch();
        if (!cur) {
            {
                const auto timer = g.sched.next_timer();
                const std::uint64_t target = timer ? std::min(*timer, g.next_vblank_us) : g.next_vblank_us;
                if (timer || !g.vblank_handlers.empty()) {
                    g.sched.advance(target > g.sched.now() ? target - g.sched.now() : 0);
                    continue;
                }
            }
            if (g.sched.advance_to_next_timer()) continue;
            bool any_waiting = false;
            for (const auto &[id, gc] : g.gctx) {
                const auto *t = g.sched.thread(id);
                if (t != nullptr && t->state == type0::ThreadState::Waiting) any_waiting = true;
            }
            g.notes.push_back(any_waiting ? "deadlock: every remaining thread is blocked with no timer pending"
                                          : "all threads have finished");
            break;
        }
        const type0::Uid id = *cur;
        const std::string label = thread_label(id);
        auto &gc = g.gctx[id];
        const auto *info = g.sched.thread(id);
        if (!gc.init) {
            gc.ctx = AllegrexContext{};
            gc.ctx.pc = info->entry;
            std::uint32_t top = g.stack_base[id] + info->stack_size - 0x40u;
            std::uint32_t arg_addr = 0;
            if (auto sa = g.start_args.find(id); sa != g.start_args.end() && !sa->second.empty()) {
                top -= (static_cast<std::uint32_t>(sa->second.size()) + 15u) & ~15u;
                arg_addr = top;
                for (std::size_t i = 0; i < sa->second.size(); ++i) g.rt->memory().store8(top + static_cast<std::uint32_t>(i), sa->second[i]);
                top -= 0x40u;
            }
            gc.ctx.set_gpr(29, top);
            gc.ctx.set_gpr(28, g_gp);
            gc.ctx.set_gpr(26, alloc(0x100u));
            gc.ctx.set_gpr(31, kExitAddress);
            gc.ctx.set_gpr(4, info->arg_size);
            if (auto t2 = g.transient_a2.find(id); t2 != g.transient_a2.end()) gc.ctx.set_gpr(6, t2->second);
            gc.ctx.set_gpr(5, arg_addr != 0 ? arg_addr : info->arg_ptr);
            gc.init = true;
            g.trace << "--- t=" << g.sched.now() << "us starting " << label << " entry=" << hex(info->entry) << " prio=" << info->priority
                    << " stack=" << info->stack_size << "\n";
            invent("$k0 (register 26): each thread gets a zeroed 256-byte scratch block (the game stores through $k0; real PSP semantics not verified)");
        } else if (gc.pending_resume) {
            gc.ctx.set_gpr(2, static_cast<std::uint32_t>(g.sched.take_resume_value(id)));
            gc.pending_resume = false;
            auto out = g.pending_event_out.find(id);
            if (out != g.pending_event_out.end()) {
                g.rt->memory().store32(out->second, g.sched.take_event_pattern(id));
                g.pending_event_out.erase(out);
            }
        }
        g.current_thread = id;
        AllegrexContext &ctx = gc.ctx;
        const AllegrexContext snapshot = ctx;
        InterpreterExit exit{};
        const auto before = interpreter_stats().instructions;
        try {
            exit = interpret_allegrex(*g.rt, ctx, kSlice);
        } catch (const std::exception &e) {
            diagnose_fault(snapshot, label, e, ctx);
            break;
        }
        const std::uint64_t executed = interpreter_stats().instructions - before;
        total += executed;
        g.instr_acc += executed;
        if (g.instr_acc >= kInstructionsPerMicrosecond) {
            g.sched.advance(g.instr_acc / kInstructionsPerMicrosecond);
            g.instr_acc %= kInstructionsPerMicrosecond;
        }
        if (g.rt->stopped()) {
            g.notes.push_back(label + ": runtime stopped: " + g.rt->stop_reason() + " at pc=" + hex(ctx.pc));
            break;
        }
        {
            const auto *ti = g.sched.thread(id);
            if (ti != nullptr && ti->name != "vblank handler" && ti->name.rfind("GE ", 0) != 0) {
                ++g.pc_samples[static_cast<std::uint32_t>(g.sched.now() / 5'000'000u)][ti->name][ctx.pc];
            }
        }
        if (exit == InterpreterExit::Budget) {
            if (g.sched.preempt_requested()) g.sched.preempt();
            continue;
        }
        if (exit != InterpreterExit::Dispatch) {
            g.notes.push_back(label + ": interpreter exit " + std::to_string(static_cast<int>(exit)) + " at pc=" + hex(ctx.pc));
            break;
        }
        if (ctx.pc == kExitAddress) {
            g.sched.exit_running(static_cast<std::int32_t>(ctx.gpr[2]));
            g.trace << "--- t=" << g.sched.now() << "us " << label << " returned from its entry function (v0=" << hex(ctx.gpr[2]) << ")\n";
            continue;
        }
        if (!handle_import(ctx, label)) break;
        g.sched.advance(1); // every kernel call costs one microsecond of virtual time (assumed)
        if (g.thread_ended) {
            g.trace << "--- t=" << g.sched.now() << "us " << label << " exited\n";
        } else if (g.blocked) {
            gc.pending_resume = true;
        } else if (g.sched.preempt_requested()) {
            g.sched.preempt();
        }
    }
    return total;
}

} // namespace

int main(int argc, char **argv) {
    try {
        if (argc < 3) {
            std::fprintf(stderr, "usage: boot_trace <ELF/PRX> <trace.txt> [max_million_instructions] [yellow.fsd] [--iso image.iso] [--seconds N] [--press name@seconds[:ms]]... [--screenshot FRAME:file.png]... [--peek ADDR]...\n");
            return 2;
        }
        for (int i = 1; i + 1 < argc; ++i) {
            if (std::string(argv[i]) == "--iso") {
                std::string err;
                auto src = std::make_shared<type0::FileSource>(argv[i + 1]);
                if (!src->ok()) throw std::runtime_error(std::string("cannot open ISO: ") + argv[i + 1]);
                g_iso = type0::DiscImage::open(src, &err);
                if (!g_iso) throw std::runtime_error("ISO not usable: " + err);
                for (int j = i; j + 2 < argc; ++j) argv[j] = argv[j + 2];
                argc -= 2;
                break;
            }
        }
        for (int i = 1; i + 1 < argc;) {
            if (std::string(argv[i]) == "--press") {
                // --press name@seconds[:milliseconds], e.g. start@5 or cross@8:200
                std::string spec = argv[i + 1];
                static const std::map<std::string, std::uint32_t> names = {{"select", 0x1}, {"start", 0x8}, {"up", 0x10}, {"right", 0x20},
                    {"down", 0x40}, {"left", 0x80}, {"l", 0x100}, {"r", 0x200}, {"triangle", 0x1000}, {"circle", 0x2000}, {"cross", 0x4000}, {"square", 0x8000}};
                const auto at = spec.find('@');
                const std::string nm = spec.substr(0, at);
                World::Press pr;
                pr.name = nm;
                auto it = names.find(nm);
                pr.mask = it != names.end() ? it->second : static_cast<std::uint32_t>(std::strtoul(nm.c_str(), nullptr, 0));
                const std::string rest = at == std::string::npos ? "0" : spec.substr(at + 1);
                const auto colon = rest.find(':');
                pr.start_us = static_cast<std::uint64_t>(std::strtod(rest.substr(0, colon).c_str(), nullptr) * 1e6);
                pr.duration_us = colon == std::string::npos ? 200000ull : static_cast<std::uint64_t>(std::strtod(rest.substr(colon + 1).c_str(), nullptr) * 1e3);
                g.presses.push_back(pr);
                for (int j = i; j + 2 < argc; ++j) argv[j] = argv[j + 2];
                argc -= 2;
                continue;
            }
            ++i;
        }
        for (int i = 1; i + 1 < argc;) {
            if (std::string(argv[i]) == "--peek") { // print the 32-bit word at a guest address at the end of the run
                g.peeks.push_back(static_cast<std::uint32_t>(std::strtoul(argv[i + 1], nullptr, 0)));
                for (int j = i; j + 2 < argc; ++j) argv[j] = argv[j + 2];
                argc -= 2;
                continue;
            }
            ++i;
        }
        for (int i = 1; i + 1 < argc;) {
            if (std::string(argv[i]) == "--screenshot") { // --screenshot FRAME:path.png
                const std::string spec = argv[i + 1];
                const auto colon = spec.find(':');
                if (colon != std::string::npos) g_shots[static_cast<std::uint32_t>(std::strtoul(spec.substr(0, colon).c_str(), nullptr, 10))] = spec.substr(colon + 1);
                for (int j = i; j + 2 < argc; ++j) argv[j] = argv[j + 2];
                argc -= 2;
                continue;
            }
            ++i;
        }
        for (int i = 1; i + 1 < argc; ++i) {
            if (std::string(argv[i]) == "--seconds") {
                g.max_virtual_us = std::strtoull(argv[i + 1], nullptr, 10) * 1'000'000ull;
                for (int j = i; j + 2 < argc; ++j) argv[j] = argv[j + 2];
                argc -= 2;
                break;
            }
        }
        const std::uint64_t limit = (argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 300ull) * 1'000'000ull;
        const std::uint32_t base = kDefaultPspUserLoadBase;
        auto elf = Elf32Image::from_file(argv[1]);
        Runtime runtime(elf.required_ram_size(base));
        g.rt = &runtime;
        if (const char *csv = std::getenv("PSPRECOMP_NIDS_CSV")) runtime.nids().load_csv(csv);
        (void)elf.load_and_relocate(runtime.memory(), base);
        const auto module = elf.find_module_info(runtime.memory(), base);
        if (!module) throw std::runtime_error("module info not found");
        const auto imports = elf.scan_imports(runtime.memory(), *module);
        for (const auto &imp : imports) {
            ImportInfo info{imp.library, imp.nid, runtime.nids().resolve(imp.library, imp.nid).value_or("")};
            g.stubs[imp.stub_address] = info;
            runtime.register_function(imp.stub_address, &dummy_function, "import");
        }
        runtime.register_function(kExitAddress, &dummy_function, "exit");
        g.disc["disc0:/psp_game/usrdir/yellow.pkg"] = {"yellow.pkg", {}, 3152795648ull, false, 0x12345u};
        g.disc["umd1:"] = {"umd1:(raw device)", {}, 0xFFFFFFFFFFFFull, false, 0};
        g.disc["umd0:"] = {"umd0:(raw device)", {}, 0xFFFFFFFFFFFFull, false, 0};
        if (argc > 4) {
            std::ifstream in(argv[4], std::ios::binary);
            std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            g.disc["disc0:/psp_game/usrdir/yellow.fsd"] = {"yellow.fsd", data, data.size(), true, 0x100u};
        }
        g.ge.set_sample_frames({1, 2, 3, 30, 100, 300, 500, 800});
        if (!g_shots.empty()) {
            g_render = std::make_unique<type0::GeSoftRenderer>([](std::uint32_t a, std::uint8_t *dst, std::size_t n) {
                auto &m = g.rt->memory();
                if (!m.contains(a, static_cast<std::uint32_t>(n))) return false;
                for (std::size_t i = 0; i < n; ++i) dst[i] = m.load8(a + static_cast<std::uint32_t>(i));
                return true;
            });
            g.ge.set_draw_hook([](const std::uint32_t *regs, const type0::GeDraw &d) { g_render->draw(regs, d); });
            g.ge.set_frame_hook([](std::uint32_t frame) {
                auto it = g_shots.find(frame);
                if (it != g_shots.end()) {
                    const type0::SoftImage *img = g_render->image(g_render->last_fb_key());
                    const bool ok = img != nullptr && type0::GeSoftRenderer::write_png(it->second, *img);
                    g.notes.push_back(std::string("screenshot of frame ") + std::to_string(frame) + (ok ? " written to " : " FAILED: ") + it->second);
                }
                g_render->frame_end();
            });
        }
        g.trace.open(argv[2]);
        g.trace << "module " << module->name << " v" << int(module->major_version) << "." << int(module->minor_version)
                << " imports=" << imports.size() << " entry=" << hex(elf.runtime_entry(base)) << "\n";

        // module_start runs as the first scheduler thread.
        g_gp = module->gp;
        const std::uint32_t ms_stack_size = 0x10000u;
        const type0::Uid ms = g.sched.create_thread("module_start", elf.runtime_entry(base), 16, ms_stack_size);
        g.stack_base[ms] = alloc(ms_stack_size);
        (void)g.sched.start_thread(ms, 0, 0);
        const std::uint64_t total = run_all(limit);
        const bool module_start_stopped = runtime.stopped();
        g.current_thread = 0;

        // Report
        g.trace << "\n=== SUMMARY ===\n";
        g.trace << "total interpreted instructions: ~" << total << " of limit " << limit << "; virtual time " << g.sched.now() << " us\n";
        g.trace << "import calls: " << g.call_seq << " (" << g.counts.size() << " distinct of " << imports.size() << ")\n";
        g.trace << "module_start stopped runtime: " << (module_start_stopped ? "yes" : "no") << "\n";
        g.trace << "\n-- GE command lists captured (never executed) --\n";
        g.trace << "events: " << (g.ge_events.size() + g.ge_events_not_listed) << " (first " << g.ge_events.size() << " listed), words scanned: " << g.ge_total_words << "\n";
        for (std::size_t i = 0; i < g.ge_events.size() && i < 40; ++i) {
            const auto &e = g.ge_events[i];
            g.trace << (e.update ? "update" : "enqueue") << " id=" << e.id << " list=" << hex(e.list) << " stall=" << hex(e.stall) << " words=" << e.words << " top commands (cmd:count) " << e.top << "\n";
        }
        for (const auto &d : g.ge_dumps) {
            g.trace << "full list dump id=" << d.id << " (" << d.words << " words; each word = command(2 hex) parameter(6 hex)):\n";
            for (std::size_t i = 0; i < d.data.size(); ++i) {
                char b[16];
                std::snprintf(b, sizeof b, "%02X:%06X ", d.data[i] >> 24, d.data[i] & 0xFFFFFFu);
                g.trace << b;
                if ((i + 1) % 8 == 0) g.trace << "\n";
            }
            g.trace << "\n";
        }
        g.trace << "command totals (cmd:count): ";
        for (const auto &[op, n] : g.ge.command_counts()) g.trace << std::hex << op << std::dec << ":" << n << " ";
        g.trace << "\n\n-- GE frame analysis (lists are analysed, never rendered) --\n";
        g.trace << "frames finished: " << g.ge.frames() << "\n";
        g.trace << "second | frames | draws | sprites | triangles | lines/points | clears | vertices | distinct textures\n";
        for (const auto &[sec, st] : g.ge.per_second()) {
            g.trace << sec << " | " << st.frames << " | " << st.draws << " | " << st.sprites << " | " << st.triangles << " | " << st.lines_points << " | "
                    << st.clears << " | " << st.vertices << " | " << st.textures.size() << "\n";
        }
        static const char *prim_names[] = {"points", "lines", "line strip", "triangles", "triangle strip", "triangle fan", "sprites", "?"};
        for (const auto &f : g.ge.samples()) {
            g.trace << "\nsample frame " << f.frame << " at t=" << f.time_us << " us: " << f.draws.size() << " draws\n";
            for (std::size_t i = 0; i < f.draws.size() && i < 70; ++i) {
                const auto &d = f.draws[i];
                char b[330];
                std::snprintf(b, sizeof b, "  #%zu %s x%u vtype=0x%06X vsize=%u vaddr=0x%08X%s tex=0x%08X fmt=%u size=0x%X width=%u fb=0x%X%s", i,
                    prim_names[d.prim_type & 7], d.count, d.vtype, d.vertex_size, d.vaddr, ((d.vtype >> 11) & 3u) ? " (indexed)" : "",
                    (d.vtype & 3u) ? d.tex_addr : 0u, d.tex_format, d.tex_size, d.tex_width, d.fb_addr, d.clear ? " CLEAR" : "");
                g.trace << b;
                if (!d.first_vertices.empty()) g.trace << " | " << d.first_vertices;
                g.trace << "\n";
            }
        }
        g.trace << "\n-- GE draw state combinations (non-zero registers in ranges 14-2F, 50-5F, C0-E9) --\n";
        {
            const auto &cs = g.ge.state_combos();
            for (std::size_t i = 0; i < cs.size(); ++i) {
                g.trace << "combo " << i << ": " << cs[i].draws << " draws, first " << cs[i].example << "\n";
                if (i == 0) {
                    g.trace << "  regs:";
                    for (const auto &[c, v] : cs[i].regs) { char b[24]; std::snprintf(b, sizeof b, " %02X:%06X", c, v); g.trace << b; }
                    g.trace << "\n";
                } else {
                    std::map<std::uint32_t, std::uint32_t> base, cur;
                    for (const auto &[c, v] : cs[0].regs) base[c] = v;
                    for (const auto &[c, v] : cs[i].regs) cur[c] = v;
                    g.trace << "  differs from combo 0:";
                    for (const auto &[c, v] : cur) if (!base.count(c) || base[c] != v) { char b[24]; std::snprintf(b, sizeof b, " %02X:%06X", c, v); g.trace << b; }
                    for (const auto &[c, v] : base) if (!cur.count(c)) { char b[24]; std::snprintf(b, sizeof b, " -%02X", c); g.trace << b; }
                    g.trace << "\n";
                }
            }
        }
        if (g_render) {
            g.trace << "\n-- software renderer notes (things skipped or approximated) --\n";
            for (const auto &[k, v] : g_render->notes) g.trace << v << " x " << k << "\n";
            if (g_render->notes.empty()) g.trace << "(none)\n";
        }
        g.trace << "\n-- virtual disc I/O (in order) --\n";
        for (const auto &l : g.io_log) g.trace << l << "\n";
        if (!g.peeks.empty()) {
            g.trace << "\n-- peeked guest memory words at the end of the run --\n";
            for (std::uint32_t a : g.peeks) g.trace << hex(a) << " = " << (runtime.memory().contains(a, 4) ? hex(runtime.memory().load32(a)) : std::string("(unmapped)")) << "\n";
        }
        g.trace << "\n-- final thread states --\n";
        for (const auto &[id, gc] : g.gctx) {
            const auto *t = g.sched.thread(id);
            if (t == nullptr || t->name == "vblank handler" || t->name.rfind("GE ", 0) == 0) continue;
            const char *st[] = {"dormant", "ready", "running", "waiting", "dead"};
            const char *wr[] = {"-", "delay", "sleep", "semaphore", "mutex", "event flag"};
            g.trace << thread_label(id) << " state=" << st[static_cast<int>(t->state)];
            if (t->state == type0::ThreadState::Waiting) g.trace << " waiting on " << wr[static_cast<int>(t->wait)] << " " << hex(t->wait_object);
            g.trace << " pc=" << hex(gc.ctx.pc) << " ra=" << hex(gc.ctx.gpr[31]) << "\n";
        }
        g.trace << "\n-- return-address candidates on each thread's stack (innermost first; a word in the code range whose previous-but-one instruction is a call) --\n";
        for (const auto &[id, gc] : g.gctx) {
            const auto *t = g.sched.thread(id);
            if (t == nullptr || t->name == "vblank handler" || t->name.rfind("GE ", 0) == 0 || t->name == "module_start") continue;
            g.trace << thread_label(id) << " pc=" << hex(gc.ctx.pc) << " ra=" << hex(gc.ctx.gpr[31]) << " :";
            int found = 0;
            auto &m = g.rt->memory();
            for (std::uint32_t a = gc.ctx.gpr[29]; found < 14 && a < gc.ctx.gpr[29] + 0x2000 && m.contains(a, 4); a += 4) {
                const std::uint32_t v = m.load32(a);
                if ((v & 3u) != 0 || v < 0x08804000u || v >= 0x08C90780u || !m.contains(v - 8, 4)) continue;
                const std::uint32_t prev = m.load32(v - 8);
                if ((prev >> 26) == 3u || (prev & 0xFC00003Fu) == 9u) { // jal or jalr
                    g.trace << " " << hex(v);
                    ++found;
                }
            }
            g.trace << "\n";
        }
        g.trace << "\n-- where each thread spends its time: top program counters per 5 second window (samples taken every 20,000 instructions) --\n";
        for (const auto &[win, threads] : g.pc_samples) {
            g.trace << "window " << win * 5 << "-" << win * 5 + 5 << " s:\n";
            for (const auto &[tname, pcs] : threads) {
                std::uint64_t total = 0;
                for (const auto &[pc, n] : pcs) total += n;
                std::vector<std::pair<std::uint32_t, std::uint32_t>> v(pcs.begin(), pcs.end());
                std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.second > b.second; });
                g.trace << "  " << tname << " (" << total << " samples):";
                for (std::size_t i = 0; i < v.size() && i < 4; ++i) g.trace << " " << hex(v[i].first) << "x" << v[i].second;
                g.trace << "\n";
            }
            const auto &calls = g.window_calls[win];
            std::vector<std::pair<std::string, std::uint64_t>> cv(calls.begin(), calls.end());
            std::sort(cv.begin(), cv.end(), [](auto &a, auto &b) { return a.second > b.second; });
            g.trace << "  import calls in this window:";
            for (std::size_t i = 0; i < cv.size() && i < 8; ++i) g.trace << " " << cv[i].first << "x" << cv[i].second;
            g.trace << "\n";
        }
        g.trace << "transient interrupt/callback threads run: " << g.transient_count << " (stacks allocated: " << g.transient_stacks_allocated << ")\n";
        for (const auto &c : g.callback_log) g.trace << "  " << c << "\n";
        g.trace << "\n-- notes / stop reasons --\n";
        for (const auto &n : g.notes) g.trace << n << "\n";
        if (g.notes.empty()) g.trace << "(none)\n";
        g.trace << "\n-- imports in order of first call --\n";
        for (const auto &n : g.first_seen_order) g.trace << n << "  x" << g.counts[n] << "\n";
        g.trace << "\n-- behaviours the fake kernel INVENTED (not verified PSP behaviour) --\n";
        for (const auto &i : g.invented) g.trace << i << "\n";
        std::printf("trace written to %s: %llu import calls, %zu distinct, ~%llu instructions\n", argv[2],
            static_cast<unsigned long long>(g.call_seq), g.counts.size(), static_cast<unsigned long long>(total));
        for (const auto &n : g.notes) std::printf("note: %s\n", n.c_str());
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
