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

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iterator>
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
    std::string last_import;
    struct VFile { std::string path; std::vector<std::uint8_t> data; std::uint64_t size{}; bool have_data{}; std::uint32_t lba{}; };
    std::map<std::string, VFile> disc;                 // lower-case path -> file
    struct Fd { std::string key; std::uint64_t pos{}; };
    std::map<std::uint32_t, Fd> fds;
    std::uint32_t next_fd{3};
    bool halt{};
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
    } else if (n == "sceKernelCreateThread") {
        Thread t;
        t.uid = g.next_uid++;
        t.name = peek_string(r[4]);
        t.entry = r[5];
        t.priority = r[6];
        t.stack_size = r[7] ? r[7] : 0x4000u;
        t.stack_base = alloc(t.stack_size);
        g.threads[t.uid] = t;
        invent("sceKernelCreateThread: allocates a stack from a private heap and returns an increasing id");
        ret(t.uid);
    } else if (n == "sceKernelStartThread") {
        auto it = g.threads.find(r[4]);
        if (it != g.threads.end()) {
            it->second.arg_size = r[5];
            it->second.arg_ptr = r[6];
            g.ready.push_back(it->second.uid);
        }
        invent("sceKernelStartThread: runs the thread later, one at a time, to completion (no preemption)");
    } else if (n == "sceKernelExitThread" || n == "sceKernelExitDeleteThread") {
        ctx.pc = kExitAddress;
    } else if (n == "sceKernelGetThreadId") {
        ret(g.current_thread);
    } else if (starts_with(n, "sceKernelCreate") && n != "sceKernelCreateFpl") {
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
        g.clock_us += 50;
        ret(static_cast<std::uint32_t>(g.clock_us));
        invent("time functions: a fake clock that advances 50 microseconds per query");
    } else if (n == "sceKernelGetSystemTimeWide" || n == "sceRtcGetCurrentTick") {
        g.clock_us += 50;
        ret(static_cast<std::uint32_t>(g.clock_us));
        ctx.set_gpr(3, static_cast<std::uint32_t>(g.clock_us >> 32));
    } else if (n == "sceKernelDelayThread" || n == "sceKernelDelayThreadCB") {
        g.clock_us += r[4];
    } else if (starts_with(n, "sceKernelWait") || starts_with(n, "sceKernelSleep") || starts_with(n, "sceKernelReceive") ||
               starts_with(n, "sceKernelLockMutex") || starts_with(n, "sceKernelLockLwMutex")) {
        // A real kernel would block; the fake one returns success and counts repeats per call site.
        invent("blocking calls (Wait*/Sleep*/Receive*/Lock*): return success immediately instead of blocking");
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

// Runs one guest context until it returns to kExitAddress, stops, or runs out of budget.
// Returns instructions executed.
std::uint64_t run_context(AllegrexContext &ctx, std::uint64_t instruction_limit, const std::string &label) {
    std::uint64_t executed = 0;
    g.thread_stuck = false;
    while (executed < instruction_limit) {
        const auto before = interpreter_stats().instructions;
        InterpreterExit exit{};
        const AllegrexContext snapshot = ctx;
        try {
            exit = interpret_allegrex(*g.rt, ctx, 5'000'000u);
        } catch (const std::exception &e) {
            // Replay from the snapshot one instruction at a time to find the faulting instruction.
            AllegrexContext replay = snapshot;
            std::string where = "unknown";
            for (std::uint64_t i = 0; i < 6'000'000u; ++i) {
                const std::uint32_t pc = replay.pc;
                try {
                    (void)interpret_allegrex(*g.rt, replay, 1u);
                } catch (const std::exception &) {
                    const auto d = decode_allegrex(g.rt->memory().load32(pc));
                    where = "pc=" + hex(pc) + " " + d.mnemonic + " rs=$" + std::to_string(d.rs) + "(" + hex(replay.gpr[d.rs]) +
                        ") rt=$" + std::to_string(d.rt) + "(" + hex(replay.gpr[d.rt]) + ") imm=" + std::to_string(d.immediate);
                    break;
                }
                if (replay.pc == kExitAddress || g.stubs.count(replay.pc) != 0) {
                    where = "none found before import/exit; replay ended at pc=" + hex(replay.pc) + " after " + std::to_string(i) + " steps (snapshot pc=" + hex(snapshot.pc) + ")";
                    break;
                }
            }
            g.notes.push_back(label + ": guest fault: " + e.what() + "; faulting instruction: " + where +
                "; ctx.pc=" + hex(ctx.pc) + " ra=" + hex(ctx.gpr[31]) + " sp=" + hex(ctx.gpr[29]) + "; last import call: " + g.last_import);
            return executed;
        }
        executed += interpreter_stats().instructions - before;
        if (g.rt->stopped()) {
            g.notes.push_back(label + ": runtime stopped: " + g.rt->stop_reason() + " at pc=" + hex(ctx.pc));
            return executed;
        }
        if (exit == InterpreterExit::Dispatch) {
            if (ctx.pc == kExitAddress) return executed;
            auto stub = g.stubs.find(ctx.pc);
            if (stub == g.stubs.end()) {
                g.notes.push_back(label + ": dispatch to unexpected registered address " + hex(ctx.pc));
                return executed;
            }
            const ImportInfo &imp = stub->second;
            const std::string display = imp.name.empty() ? imp.library + ":" + hex(imp.nid) : imp.name;
            g.last_import = display + " ra=" + hex(ctx.gpr[31]);
            ++g.call_seq;
            ++g.counts[display];
            if (g.seen.insert(display).second) g.first_seen_order.push_back(display);
            if (g.trace_lines < 3000) {
                g.trace << "#" << g.call_seq << " [" << label << "] " << display << " (" << imp.library << ") "
                        << describe_args(ctx) << " ra=" << hex(ctx.gpr[31]) << "\n";
                ++g.trace_lines;
            }
            const std::string site = display + "@" + hex(ctx.gpr[31]);
            if (++g.site_counts[site] == kStuckThreshold) {
                g.stuck_reason = label + ": repeated call " + display + " from ra=" + hex(ctx.gpr[31]) + " " +
                    std::to_string(kStuckThreshold) + " times (polling loop?)";
                g.notes.push_back(g.stuck_reason);
                g.thread_stuck = true;
                return executed;
            }
            fake_kernel(imp, ctx, stub->first);
            if (g.halt) return executed;
            continue;
        }
        if (exit == InterpreterExit::Budget) continue;
        g.notes.push_back(label + ": interpreter exit " + std::to_string(static_cast<int>(exit)) + " at pc=" + hex(ctx.pc));
        return executed;
    }
    g.notes.push_back(label + ": instruction limit reached at pc=" + hex(ctx.pc));
    return executed;
}

} // namespace

int main(int argc, char **argv) {
    try {
        if (argc < 3) {
            std::fprintf(stderr, "usage: boot_trace <ELF/PRX> <trace.txt> [max_million_instructions] [yellow.fsd]\n");
            return 2;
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
        g.trace.open(argv[2]);
        g.trace << "module " << module->name << " v" << int(module->major_version) << "." << int(module->minor_version)
                << " imports=" << imports.size() << " entry=" << hex(elf.runtime_entry(base)) << "\n";

        // module_start
        AllegrexContext ctx{};
        ctx.pc = elf.runtime_entry(base);
        const std::uint32_t stack_size = 0x10000u;
        const std::uint32_t stack = alloc(stack_size);
        ctx.set_gpr(29, stack + stack_size - 0x20u);
        ctx.set_gpr(28, module->gp);
        ctx.set_gpr(26, alloc(0x100u));
        invent("$k0 (register 26): each thread gets a zeroed 256-byte scratch block (the game stores through $k0; real PSP semantics not verified)");
        ctx.set_gpr(31, kExitAddress);
        ctx.set_gpr(4, 0u);
        ctx.set_gpr(5, 0u);
        std::uint64_t total = run_context(ctx, limit, "module_start");
        g.trace << "module_start returned v0=" << hex(ctx.gpr[2]) << " after ~" << total << " instructions\n";
        const bool module_start_stopped = runtime.stopped();

        // Threads started by the game, run one after another.
        std::size_t guard = 0;
        while (!g.ready.empty() && !runtime.stopped() && !g.halt && total < limit && ++guard < 64) {
            const std::uint32_t uid = g.ready.front();
            g.ready.pop_front();
            const Thread t = g.threads[uid];
            AllegrexContext tc{};
            tc.pc = t.entry;
            g.current_thread = uid;
            tc.set_gpr(28, module->gp);
            tc.set_gpr(26, alloc(0x100u));
            tc.set_gpr(29, t.stack_base + t.stack_size - 0x40u);
            tc.set_gpr(31, kExitAddress);
            tc.set_gpr(4, t.arg_size);
            tc.set_gpr(5, t.arg_ptr);
            const std::string label = "thread " + hex(uid) + (t.name.empty() ? "" : " \"" + t.name + "\"");
            g.trace << "--- starting " << label << " entry=" << hex(t.entry) << " prio=" << t.priority << " stack=" << t.stack_size << "\n";
            total += run_context(tc, limit - total, label);
            g.trace << "--- " << label << " ended at pc=" << hex(tc.pc) << "\n";
        }
        g.current_thread = 0;

        // Report
        g.trace << "\n=== SUMMARY ===\n";
        g.trace << "total interpreted instructions: ~" << total << " of limit " << limit << "\n";
        g.trace << "import calls: " << g.call_seq << " (" << g.counts.size() << " distinct of " << imports.size() << ")\n";
        g.trace << "module_start stopped runtime: " << (module_start_stopped ? "yes" : "no") << "\n";
        g.trace << "\n-- virtual disc I/O (in order) --\n";
        for (const auto &l : g.io_log) g.trace << l << "\n";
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
