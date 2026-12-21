// Tests for the Type-0 host kernel layer (scheduler, disc image). Synthetic data only.
#include "disc_image.hpp"
#include "ge_analyzer.hpp"
#include "ge_soft_renderer.hpp"
#include "kernel_errors.hpp"
#include "scheduler.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <algorithm>
#include <map>
#include <string>
#include <vector>

using namespace type0;

static int g_failures = 0;
#define CHECK(cond, msg)                                                          \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);    \
            ++g_failures;                                                         \
        }                                                                         \
    } while (0)

// ------------------------------------------------------------------ scheduler tests
static void test_priority_and_fifo() {
    Scheduler s;
    const Uid a = s.create_thread("a", 0x100, 20, 0x1000);
    const Uid b = s.create_thread("b", 0x200, 10, 0x1000);
    const Uid c = s.create_thread("c", 0x300, 20, 0x1000);
    CHECK(s.start_thread(a, 0, 0) == kOk && s.start_thread(b, 0, 0) == kOk && s.start_thread(c, 0, 0) == kOk, "start");
    CHECK(s.dispatch() == b, "highest priority (lowest number) runs first");
    s.exit_running(0);
    CHECK(s.dispatch() == a, "equal priority is first come first served");
    s.yield();
    CHECK(s.dispatch() == c, "yield sends the thread to the tail");
    s.yield();
    CHECK(s.dispatch() == a, "round robin continues");
    CHECK(s.thread(b)->state == ThreadState::Dead, "exited thread is dead");
}

static void test_delay_and_idle() {
    Scheduler s;
    const Uid t = s.create_thread("t", 0, 16, 0x1000);
    (void)s.start_thread(t, 0, 0);
    CHECK(s.dispatch() == t, "t runs");
    const auto r = s.delay(1000);
    CHECK(r.blocked, "delay blocks");
    CHECK(!s.dispatch().has_value(), "nothing ready while delayed");
    CHECK(!s.idle_deadlock(), "a timer is pending, so not deadlocked");
    CHECK(s.next_timer() == 1000, "next_timer reports the pending wake-up");
    CHECK(s.advance_to_next_timer() && s.now() == 1000, "idle jumps to the timer");
    CHECK(!s.next_timer().has_value(), "no timers left");
    CHECK(s.dispatch() == t && s.take_resume_value(t) == kOk, "thread resumes with success");
}

static void test_semaphore_block_signal_preempt() {
    Scheduler s;
    const Uid lo = s.create_thread("lo", 0, 30, 0x1000);
    const Uid hi = s.create_thread("hi", 0, 10, 0x1000);
    const Uid sem = s.create_sema("sem", 0, 5);
    (void)s.start_thread(hi, 0, 0);
    CHECK(s.dispatch() == hi, "hi runs");
    CHECK(s.sema_wait(sem, 1, std::nullopt).blocked, "hi blocks on an empty semaphore");
    (void)s.start_thread(lo, 0, 0);
    CHECK(s.dispatch() == lo, "lo runs while hi waits");
    CHECK(s.sema_signal(sem, 1) == kOk, "signal");
    CHECK(s.thread(hi)->state == ThreadState::Ready, "hi is ready after the signal");
    CHECK(s.preempt_requested(), "hi outranks the running lo, preemption requested");
    s.preempt();
    CHECK(s.dispatch() == hi && s.take_resume_value(hi) == kOk, "hi resumes with success");
    CHECK(s.sema_count(sem) == 0, "the unit was consumed by the waiter");
    s.exit_running(0);
    CHECK(s.dispatch() == lo, "preempted lo continues");
}

static void test_semaphore_timeout_and_delete() {
    Scheduler s;
    const Uid t = s.create_thread("t", 0, 16, 0x1000);
    const Uid u = s.create_thread("u", 0, 17, 0x1000);
    const Uid sem = s.create_sema("sem", 0, 5);
    (void)s.start_thread(t, 0, 0);
    (void)s.start_thread(u, 0, 0);
    CHECK(s.dispatch() == t, "t runs");
    CHECK(s.sema_wait(sem, 1, 500).blocked, "timed wait blocks");
    CHECK(s.dispatch() == u, "u runs");
    CHECK(s.sema_wait(sem, 1, std::nullopt).blocked, "untimed wait blocks");
    CHECK(s.advance_to_next_timer() && s.now() == 500, "timer fires");
    CHECK(s.dispatch() == t && s.take_resume_value(t) == kErrWaitTimeout, "timed waiter gets the timeout error");
    s.exit_running(0);
    CHECK(s.delete_sema(sem) == kOk, "delete");
    CHECK(s.dispatch() == u && s.take_resume_value(u) == kErrWaitDeleted, "remaining waiter is released with the delete error");
    CHECK(s.sema_signal(sem, 1) == kErrUnknownUid, "deleted semaphore is gone");
}

static void test_sleep_wakeup() {
    Scheduler s;
    const Uid t = s.create_thread("t", 0, 16, 0x1000);
    (void)s.start_thread(t, 0, 0);
    CHECK(s.dispatch() == t, "t runs");
    CHECK(s.wakeup(t) == kOk, "wakeup before sleep is counted");
    CHECK(!s.sleep().blocked, "sleep returns at once after a prior wakeup");
    CHECK(s.sleep().blocked, "next sleep blocks");
    CHECK(!s.dispatch().has_value(), "sleeping thread is not runnable");
    CHECK(s.idle_deadlock(), "a sleeper with no timer and no one to wake it is a deadlock");
    CHECK(s.wakeup(t) == kOk, "wakeup");
    CHECK(s.dispatch() == t && s.take_resume_value(t) == kOk, "woken");
}

static void test_semaphore_fifo_needs() {
    Scheduler s;
    const Uid a = s.create_thread("a", 0, 16, 0x1000), b = s.create_thread("b", 0, 16, 0x1000);
    const Uid c = s.create_thread("c", 0, 16, 0x1000);
    const Uid sem = s.create_sema("sem", 0, 10);
    (void)s.start_thread(a, 0, 0);
    (void)s.start_thread(b, 0, 0);
    (void)s.start_thread(c, 0, 0);
    CHECK(s.dispatch() == a, "a");
    (void)s.sema_wait(sem, 3, std::nullopt);
    CHECK(s.dispatch() == b, "b");
    (void)s.sema_wait(sem, 1, std::nullopt);
    CHECK(s.dispatch() == c, "c runs and signals");
    (void)s.sema_signal(sem, 2);
    CHECK(s.thread(a)->state == ThreadState::Waiting && s.thread(b)->state == ThreadState::Waiting,
        "strict FIFO: b (needs 1) does not overtake a (needs 3)");
    (void)s.sema_signal(sem, 2);
    CHECK(s.thread(a)->state == ThreadState::Ready && s.thread(b)->state == ThreadState::Ready, "both released once enough is available");
    CHECK(s.sema_count(sem) == 0, "count is 4 - 3 - 1 = 0");
}

static void test_mutex() {
    Scheduler s;
    const Uid a = s.create_thread("a", 0, 16, 0x1000), b = s.create_thread("b", 0, 16, 0x1000);
    const Uid plain = s.create_mutex("plain", false), rec = s.create_mutex("rec", true);
    (void)s.start_thread(a, 0, 0);
    (void)s.start_thread(b, 0, 0);
    CHECK(s.dispatch() == a, "a runs");
    CHECK(!s.mutex_lock(plain, 1, std::nullopt).blocked && s.mutex_owner(plain) == a, "a takes the free mutex");
    CHECK(s.mutex_lock(plain, 1, std::nullopt).value == Scheduler::kWouldBlock, "relocking a non-recursive mutex is an error, not a deadlock");
    CHECK(!s.mutex_lock(rec, 2, std::nullopt).blocked && !s.mutex_lock(rec, 1, std::nullopt).blocked, "recursive mutex can be taken repeatedly");
    CHECK(s.mutex_unlock(rec, 3) == kOk && !s.mutex_owner(rec).has_value(), "recursive unlock of the full count frees it");
    s.yield();
    CHECK(s.dispatch() == b, "b runs");
    CHECK(s.mutex_lock(plain, 1, std::nullopt).blocked, "b blocks on a's mutex");
    CHECK(s.dispatch() == a, "a continues");
    CHECK(s.mutex_unlock(plain, 1) == kOk, "a unlocks");
    CHECK(s.mutex_owner(plain) == b && s.thread(b)->state == ThreadState::Ready, "ownership passes to the first waiter");
    CHECK(s.mutex_unlock(plain, 1) == Scheduler::kWouldBlock, "a no longer owns it, so unlocking fails");
    s.yield();
    CHECK(s.dispatch() == b && s.take_resume_value(b) == kOk, "b resumes holding the mutex");
}

static void test_event_flags() {
    Scheduler s;
    const Uid a = s.create_thread("a", 0, 16, 0x1000), b = s.create_thread("b", 0, 16, 0x1000);
    const Uid ev = s.create_event_flag("ev", 0);
    (void)s.start_thread(a, 0, 0);
    (void)s.start_thread(b, 0, 0);
    CHECK(s.dispatch() == a, "a runs");
    CHECK(s.event_wait(ev, 0x3, Scheduler::kEvClearBits, std::nullopt).blocked, "AND wait on an empty flag blocks");
    CHECK(s.dispatch() == b, "b runs");
    CHECK(s.set_event_flag(ev, 0x1) == kOk && s.thread(a)->state == ThreadState::Waiting, "one of two required bits does not release the AND waiter");
    CHECK(s.set_event_flag(ev, 0x6) == kOk && s.thread(a)->state == ThreadState::Ready, "all required bits release it");
    CHECK(s.take_event_pattern(a) == 0x7, "waiter sees the pattern at wake-up");
    CHECK(s.event_pattern(ev) == 0x4, "clear-bits mode removed only the waited bits");
    std::uint32_t seen = 0;
    CHECK(s.event_poll(ev, 0x8, Scheduler::kEvWaitOr, &seen) == Scheduler::kWouldBlock && seen == 0x4, "poll reports the pattern but does not block");
    CHECK(s.clear_event_flag(ev, 0) == kOk && s.event_pattern(ev) == 0, "clear keeps only the bits in the mask");
    s.exit_running(0);
    CHECK(s.dispatch() == a, "a resumes");
    CHECK(s.event_wait(ev, 0x10, Scheduler::kEvWaitOr, 100).blocked, "OR wait with a timeout blocks");
    CHECK(s.advance_to_next_timer() && s.dispatch() == a && s.take_resume_value(a) == kErrWaitTimeout, "event wait timeout");
}

// ----------------------------------------------------------------------- disc tests
class MemSource final : public ByteSource {
public:
    explicit MemSource(std::vector<std::uint8_t> d) : data_(std::move(d)) {}
    std::uint64_t size() const override { return data_.size(); }
    std::size_t read(std::uint64_t off, void *dst, std::size_t len) const override {
        if (off >= data_.size()) return 0;
        len = static_cast<std::size_t>(std::min<std::uint64_t>(len, data_.size() - off));
        std::memcpy(dst, &data_[off], len);
        return len;
    }

private:
    std::vector<std::uint8_t> data_;
};

// Virtual 6 GiB image: the first four bytes of every sector hold that sector's number (little endian),
// the rest is zero. Used to prove 64-bit sector addressing.
class PatternSource final : public ByteSource {
public:
    std::uint64_t size() const override { return 6ull << 30; }
    std::size_t read(std::uint64_t off, void *dst, std::size_t len) const override {
        if (off >= size()) return 0;
        len = static_cast<std::size_t>(std::min<std::uint64_t>(len, size() - off));
        auto *p = static_cast<std::uint8_t *>(dst);
        for (std::size_t i = 0; i < len; ++i) {
            const std::uint64_t pos = off + i;
            const std::uint64_t sector = pos / 2048;
            const std::uint64_t within = pos % 2048;
            p[i] = within < 4 ? static_cast<std::uint8_t>(sector >> (8 * within)) : 0;
        }
        return len;
    }
};

struct DirNode {
    std::map<std::string, DirNode> dirs;
    std::map<std::string, std::pair<std::vector<std::uint8_t>, std::uint64_t>> files; // data, declared size (0 = data size)
    std::uint32_t lba{};
    std::uint32_t size{kSectorSize};
};

static void put32(std::vector<std::uint8_t> &v, std::size_t o, std::uint32_t x) {
    for (int i = 0; i < 4; ++i) v[o + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(x >> (8 * i));
}

static std::vector<std::uint8_t> record(const std::string &name, std::uint32_t lba, std::uint32_t size, bool dir) {
    std::size_t len = 33 + name.size();
    if (len & 1) ++len;
    std::vector<std::uint8_t> r(len, 0);
    r[0] = static_cast<std::uint8_t>(len);
    put32(r, 2, lba);
    put32(r, 10, size);
    r[25] = dir ? 2 : 0;
    r[32] = static_cast<std::uint8_t>(name.size());
    std::memcpy(&r[33], name.data(), name.size());
    return r;
}

static std::vector<std::uint8_t> build_iso(const std::map<std::string, std::pair<std::vector<std::uint8_t>, std::uint64_t>> &files) {
    DirNode root;
    for (const auto &[path, f] : files) {
        DirNode *d = &root;
        std::size_t start = 0, slash;
        while ((slash = path.find('/', start)) != std::string::npos) {
            d = &d->dirs[path.substr(start, slash - start)];
            start = slash + 1;
        }
        d->files[path.substr(start)] = f;
    }
    std::uint32_t next = 18;
    std::vector<DirNode *> order;
    std::vector<DirNode *> stack{&root};
    while (!stack.empty()) {
        DirNode *d = stack.back();
        stack.pop_back();
        d->lba = next++;
        order.push_back(d);
        for (auto &[n, c] : d->dirs) stack.push_back(&c);
    }
    std::vector<std::pair<const std::vector<std::uint8_t> *, std::uint32_t>> payloads;
    std::function<void(DirNode &)> place = [&](DirNode &d) {
        for (auto &[n, f] : d.files) {
            (void)n;
            payloads.push_back({&f.first, next});
            next += static_cast<std::uint32_t>(std::max<std::size_t>(1, (f.first.size() + kSectorSize - 1) / kSectorSize));
        }
        for (auto &[n, c] : d.dirs) place(c);
    };
    // second pass assigns file lbas and builds directory sectors
    std::map<const std::vector<std::uint8_t> *, std::uint32_t> file_lba;
    place(root);
    for (auto &p : payloads) file_lba[p.first] = p.second;
    std::vector<std::uint8_t> img(static_cast<std::size_t>(next) * kSectorSize, 0);
    std::function<void(DirNode &, std::uint32_t)> write_dir = [&](DirNode &d, std::uint32_t parent_lba) {
        std::vector<std::uint8_t> sector;
        auto add = [&](const std::vector<std::uint8_t> &r) { sector.insert(sector.end(), r.begin(), r.end()); };
        add(record(std::string(1, '\0'), d.lba, kSectorSize, true));
        add(record(std::string(1, '\1'), parent_lba, kSectorSize, true));
        for (auto &[n, c] : d.dirs) add(record(n, c.lba, kSectorSize, true));
        for (auto &[n, f] : d.files) {
            const std::uint64_t declared = f.second ? f.second : f.first.size();
            add(record(n + ";1", file_lba[&f.first], static_cast<std::uint32_t>(declared), false));
        }
        std::memcpy(&img[static_cast<std::size_t>(d.lba) * kSectorSize], sector.data(), sector.size());
        for (auto &[n, c] : d.dirs) write_dir(c, d.lba);
    };
    write_dir(root, root.lba);
    for (auto &p : payloads) std::memcpy(&img[static_cast<std::size_t>(p.second) * kSectorSize], p.first->data(), p.first->size());
    std::uint8_t *pvd = &img[16 * kSectorSize];
    pvd[0] = 1;
    std::memcpy(pvd + 1, "CD001", 5);
    std::memcpy(pvd + 40, "TESTVOL", 7);
    auto rec = record(std::string(1, '\0'), root.lba, kSectorSize, true);
    std::memcpy(pvd + 156, rec.data(), std::min<std::size_t>(rec.size(), 34));
    return img;
}

static void test_disc_parse_and_read() {
    std::vector<std::uint8_t> boot(5000);
    for (std::size_t i = 0; i < boot.size(); ++i) boot[i] = static_cast<std::uint8_t>(i * 7);
    std::map<std::string, std::pair<std::vector<std::uint8_t>, std::uint64_t>> files;
    files["PSP_GAME/SYSDIR/EBOOT.BIN"] = {boot, 0};
    files["PSP_GAME/USRDIR/MODULE/libx.prx"] = {std::vector<std::uint8_t>(100, 0xAB), 0};
    files["PSP_GAME/USRDIR/big.pkg"] = {{}, 3152795648ull}; // declared only; data not present
    files["UMD_DATA.BIN"] = {std::vector<std::uint8_t>(48, 1), 0};
    std::string err;
    auto img = DiscImage::open(std::make_shared<MemSource>(build_iso(files)), &err);
    CHECK(img != nullptr, ("open failed: " + err).c_str());
    if (!img) return;
    CHECK(img->volume_id() == "TESTVOL", "volume id");
    auto e = img->find("disc0:/psp_game/sysdir/eboot.bin");
    CHECK(e.has_value() && e->size == 5000 && !e->directory, "find is case-insensitive and understands the device prefix");
    auto e2 = img->find("/PSP_GAME/USRDIR/MODULE/LIBX.PRX");
    CHECK(e2.has_value() && e2->size == 100, "nested path");
    CHECK(!img->find("disc0:/PSP_GAME/NOPE").has_value(), "missing file");
    auto big = img->find("disc0:/PSP_GAME/USRDIR/big.pkg");
    CHECK(big.has_value() && big->size == 3152795648ull, "size above 2 GiB survives parsing");
    std::vector<std::uint8_t> buf(300);
    CHECK(img->read_file(*e, 2040, buf.data(), 300) == 300, "read across a sector boundary");
    bool same = true;
    for (std::size_t i = 0; i < 300; ++i) same = same && buf[i] == boot[2040 + i];
    CHECK(same, "read bytes match");
    CHECK(img->read_file(*e, 4990, buf.data(), 300) == 10, "read is clamped to the file size");
    CHECK(img->find("PSP_GAME")->directory, "directories are listed");
}

static void test_disc_rejects_bad_input() {
    std::string err;
    std::vector<std::uint8_t> cso(100 * kSectorSize, 0);
    std::memcpy(cso.data(), "CISO", 4);
    CHECK(DiscImage::open(std::make_shared<MemSource>(cso), &err) == nullptr && err.find("CSO") != std::string::npos, "CSO rejected with a reason");
    CHECK(DiscImage::open(std::make_shared<MemSource>(std::vector<std::uint8_t>(40 * kSectorSize, 0)), &err) == nullptr, "non-ISO rejected");
}

static void test_raw_sectors_beyond_4gib() {
    // Construct a small valid ISO header on top of the pattern source is not needed: read_sectors is
    // independent of the file table. Use a MemSource-backed image to get a DiscImage, but call the
    // 64-bit path through a PatternSource-backed one built from the same ISO prefix.
    std::map<std::string, std::pair<std::vector<std::uint8_t>, std::uint64_t>> files;
    files["A.BIN"] = {std::vector<std::uint8_t>(10, 1), 0};
    std::string err;
    auto small = DiscImage::open(std::make_shared<MemSource>(build_iso(files)), &err);
    CHECK(small != nullptr, "small iso");
    class Overlay final : public ByteSource {
    public:
        Overlay(std::vector<std::uint8_t> head) : head_(std::move(head)) {}
        std::uint64_t size() const override { return 6ull << 30; }
        std::size_t read(std::uint64_t off, void *dst, std::size_t len) const override {
            if (off < head_.size()) {
                len = static_cast<std::size_t>(std::min<std::uint64_t>(len, head_.size() - off));
                std::memcpy(dst, &head_[off], len);
                return len;
            }
            return pattern_.read(off, dst, len);
        }

    private:
        std::vector<std::uint8_t> head_;
        PatternSource pattern_;
    };
    auto big = DiscImage::open(std::make_shared<Overlay>(build_iso(files)), &err);
    CHECK(big != nullptr, "overlay iso");
    if (!big) return;
    std::vector<std::uint8_t> out(2048 * 3);
    const std::uint64_t first = (5ull << 30) / 2048 + 7; // about 5 GiB in
    CHECK(big->read_sectors(first, 3, out.data()) == 3, "three sectors read at a 64-bit position");
    auto sector_stamp = [&](std::size_t n) {
        return static_cast<std::uint32_t>(out[n * 2048]) | (static_cast<std::uint32_t>(out[n * 2048 + 1]) << 8) |
               (static_cast<std::uint32_t>(out[n * 2048 + 2]) << 16) | (static_cast<std::uint32_t>(out[n * 2048 + 3]) << 24);
    };
    CHECK(sector_stamp(0) == first && sector_stamp(1) == first + 1 && sector_stamp(2) == first + 2,
        "each sector read carries the right full 64-bit-derived sector number");
    const std::uint64_t last = (6ull << 30) / 2048 - 1;
    CHECK(big->read_sectors(last, 3, out.data()) == 1, "read stops at the end of the image");
}

// ------------------------------------------------------------------------- GE analyzer tests
static std::uint32_t cmd(std::uint32_t op, std::uint32_t param) { return (op << 24) | (param & 0xFFFFFFu); }

static void test_ge_analyzer() {
    std::map<std::uint32_t, std::uint32_t> mem; // key: address masked to 0x0FFFFFFF
    auto put = [&](std::uint32_t addr, std::uint32_t w) { mem[addr & 0x0FFFFFFFu] = w; };
    // List at 0x08BC6F40 (read through the uncached mirror 0x48BC6F40 by the caller).
    std::uint32_t a = 0x08BC6F40u;
    for (std::uint32_t w : {cmd(0x10, 0x080000), cmd(0x12, 0x80011C), cmd(0x01, 0x100000), cmd(0xD3, 0x000701), cmd(0x04, 0x060002),
             cmd(0xD3, 0x000000), cmd(0x08, 0xBC7000)}) {
        put(a, w);
        a += 4;
    }
    a = 0x08BC7000u; // continuation reached by the JUMP
    for (std::uint32_t w : {cmd(0xA8, 0x080080), cmd(0xA0, 0xBC6680), cmd(0xB8, 0x000507), cmd(0xC3, 0x000004), cmd(0x12, 0x80011C),
             cmd(0x04, 0x030003), cmd(0x0F, 0x000000), cmd(0x0C, 0x000000)}) {
        put(a, w);
        a += 4;
    }
    // Vertex data at 0x08100000: v0 = rgba(255,0,0,255) pos16(10,20,0); v1 = rgba(0,255,0,128) pos16(480,272,0); 12 bytes each.
    const std::uint8_t verts[24] = {255, 0, 0, 255, 10, 0, 20, 0, 0, 0, 0, 0, 0, 255, 0, 128, 0xE0, 0x01, 0x10, 0x01, 0, 0, 0, 0};
    for (std::uint32_t i = 0; i < 24; i += 4) {
        std::uint32_t w;
        std::memcpy(&w, verts + i, 4);
        put(0x08100000u + i, w);
    }
    GeAnalyzer::Read32 r32 = [&](std::uint32_t addr) -> std::optional<std::uint32_t> {
        auto it = mem.find(addr & 0x0FFFFFFFu);
        if (it == mem.end()) return std::nullopt;
        return it->second;
    };
    GeAnalyzer::ReadBytes rb = [&](std::uint32_t addr, std::uint8_t *dst, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            auto it = mem.find((addr + static_cast<std::uint32_t>(i)) & 0x0FFFFFFCu);
            if (it == mem.end()) return false;
            dst[i] = static_cast<std::uint8_t>(it->second >> (8 * ((addr + i) & 3u)));
        }
        return true;
    };
    CHECK(GeAnalyzer::vertex_size(0x80011C) == 12, "vertex size: 8888 colour + 3 shorts, aligned to 4");
    CHECK(GeAnalyzer::vertex_size(0x000113) == 24 || GeAnalyzer::vertex_size(0x000113) != 0, "vertex size of a float vertex is computed");
    GeAnalyzer an;
    GeAnalyzer::Cursor cur{0x48BC6F40u, false};
    std::vector<GeAnalyzer::Trigger> trig;
    // First run stops at the stall, which is given as an uncached mirror and falls inside the continuation.
    const std::uint32_t n1 = an.run(r32, rb, cur, 0x48BC7010u, 1500000, trig);
    CHECK(n1 == 7 + 4, "stall inside the jumped-to region stops after the right number of words");
    CHECK(an.frames() == 0 && trig.empty(), "FINISH not reached yet");
    const std::uint32_t n2 = an.run(r32, rb, cur, 0x48BC7020u, 1500000, trig);
    CHECK(n2 == 4 && cur.done, "second run processes the remaining words and END completes the list");
    const std::uint32_t n3 = an.run(r32, rb, cur, 0x48BC7020u, 1500000, trig);
    CHECK(n3 == 0, "a finished list processes nothing more");
    GeAnalyzer an2;
    GeAnalyzer::Cursor c2{0x48BC6F40u, false};
    std::vector<GeAnalyzer::Trigger> t2;
    (void)an2.run(r32, rb, c2, 0, 1500000, t2);
    CHECK(c2.done, "END command completes the list");
    CHECK(an2.frames() == 1 && t2.size() == 1 && t2[0].op == 0x0F, "FINISH counts one frame and is reported as a trigger");
    CHECK(an2.samples().empty(), "frame 0 is not a requested sample frame");
    const auto &sec = an2.per_second().at(1);
    CHECK(sec.draws == 2 && sec.sprites == 1 && sec.triangles == 1 && sec.clears == 1 && sec.frames == 1, "per-second draw statistics");
    GeAnalyzer an3;
    an3.set_sample_frames({0});
    GeAnalyzer::Cursor c3{0x48BC6F40u, false};
    std::vector<GeAnalyzer::Trigger> t3;
    (void)an3.run(r32, rb, c3, 0, 2'500'000, t3);
    CHECK(an3.samples().size() == 1 && an3.samples()[0].draws.size() == 2, "sample frame keeps its draws");
    const GeDraw &d0 = an3.samples()[0].draws[0];
    CHECK(d0.prim_type == 6 && d0.count == 2 && d0.clear && d0.vaddr == 0x08100000u, "first draw: clear-mode sprites at the vertex address from BASE|VADDR");
    CHECK(d0.first_vertices.find("rgba(255,0,0,255)") != std::string::npos && d0.first_vertices.find("pos16(10,20,0)") != std::string::npos &&
              d0.first_vertices.find("pos16(480,272,0)") != std::string::npos,
        "vertices are decoded from guest memory");
    const GeDraw &d1 = an3.samples()[0].draws[1];
    CHECK(an3.state_combos().size() >= 1 && an3.state_combos()[0].draws >= 1, "state combinations are recorded");
    CHECK(d1.prim_type == 3 && !d1.clear && d1.tex_addr == 0x08BC6680u && d1.tex_width == 0x80 && d1.tex_size == 0x507 && d1.tex_format == 4,
        "second draw: texture state is captured from the registers");
}

// ------------------------------------------------------------------ software renderer tests
static void test_soft_renderer() {
    std::map<std::uint32_t, std::uint8_t> bytes;
    auto put8 = [&](std::uint32_t a, std::uint8_t v) { bytes[a] = v; };
    auto put16 = [&](std::uint32_t a, std::int16_t v) { put8(a, static_cast<std::uint8_t>(v & 0xFF)); put8(a + 1, static_cast<std::uint8_t>((v >> 8) & 0xFF)); };
    GeAnalyzer::ReadBytes rb = [&](std::uint32_t a, std::uint8_t *dst, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            auto it = bytes.find(a + static_cast<std::uint32_t>(i));
            if (it == bytes.end()) return false;
            dst[i] = it->second;
        }
        return true;
    };
    // untextured vertex: rgba 8888 + pos16 (12 bytes, vtype 0x80011C)
    auto put_vertex_plain = [&](std::uint32_t a, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t al, int x, int y) {
        put8(a, r); put8(a + 1, g); put8(a + 2, b); put8(a + 3, al);
        put16(a + 4, static_cast<std::int16_t>(x)); put16(a + 6, static_cast<std::int16_t>(y)); put16(a + 8, 0); put16(a + 10, 0);
    };
    // textured vertex: u16 uv + rgba + pos16 (16 bytes, vtype 0x80011E)
    auto put_vertex_tex = [&](std::uint32_t a, int u, int v, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t al, int x, int y) {
        put16(a, static_cast<std::int16_t>(u)); put16(a + 2, static_cast<std::int16_t>(v));
        put8(a + 4, r); put8(a + 5, g); put8(a + 6, b); put8(a + 7, al);
        put16(a + 8, static_cast<std::int16_t>(x)); put16(a + 10, static_cast<std::int16_t>(y)); put16(a + 12, 0); put16(a + 14, 0);
    };
    GeSoftRenderer sr(rb);
    std::uint32_t regs[256]{};
    GeDraw d;
    d.prim_type = 6;
    d.count = 2;
    d.fb_addr = 0x88000;

    // 1. clear: full screen to (10,20,30)
    put_vertex_plain(0x1000, 10, 20, 30, 255, 0, 0);
    put_vertex_plain(0x100C, 10, 20, 30, 255, 480, 272);
    regs[0xD3] = 0x701;
    d.vtype = 0x80011C; d.vaddr = 0x1000; d.vertex_size = GeAnalyzer::vertex_size(d.vtype);
    sr.draw(regs, d);
    const SoftImage *img = sr.image(0x88000);
    CHECK(img != nullptr, "an image exists for the frame-buffer key");
    CHECK(img && (img->rgba[5 * 480 + 5] & 0xFFFFFF) == (10u | (20u << 8) | (30u << 16)), "clear fills the whole buffer with the vertex colour");
    CHECK(img && (img->rgba[271 * 480 + 479] & 0xFFFFFF) == (10u | (20u << 8) | (30u << 16)), "clear reaches the last pixel");

    // 2. 4-bit palette texture 8x2: row 0 = 0,1,0,1,... row 1 = 1,0,1,0,...; entry 0 transparent, entry 1 opaque red.
    regs[0xD3] = 0;
    for (std::uint32_t i = 0; i < 4; ++i) put8(0x2000 + i, 0x10); // row 0: 4 bytes (8 texels): low nibble 0, high nibble 1
    for (std::uint32_t i = 0; i < 4; ++i) put8(0x2004 + i, 0x01); // row 1: low nibble 1, high nibble 0
    for (std::uint32_t i = 0; i < 64; ++i) put8(0x3000 + i, 0);   // palette entries 0..15 (8888)
    put8(0x3004, 255); put8(0x3005, 0); put8(0x3006, 0); put8(0x3007, 255); // entry 1 = opaque red
    put_vertex_tex(0x4000, 0, 0, 255, 255, 255, 255, 100, 100);
    put_vertex_tex(0x4010, 8, 2, 255, 255, 255, 255, 108, 102);
    d.vtype = 0x80011E; d.vaddr = 0x4000; d.vertex_size = GeAnalyzer::vertex_size(d.vtype);
    d.tex_addr = 0x2000;
    regs[0x1E] = 1; regs[0x21] = 1; regs[0x22] = 1;
    regs[0xDB] = 0x000006;       // alpha test: greater than 0
    regs[0xDF] = 0x32;           // blend: source alpha, one minus source alpha, add
    regs[0xC3] = 4; regs[0xB8] = 0x103; regs[0xA8] = 8;
    regs[0xB0] = 0x3000; regs[0xC5] = 0x00FF03; regs[0xC4] = 2; regs[0xC9] = 0x100; regs[0xC7] = 0x101;
    sr.draw(regs, d);
    img = sr.image(0x88000);
    const std::uint32_t bg = 10u | (20u << 8) | (30u << 16);
    CHECK(img && (img->rgba[100 * 480 + 100] & 0xFFFFFF) == bg, "transparent palette entry is dropped by the alpha test");
    CHECK(img && (img->rgba[100 * 480 + 101] & 0xFFFFFF) == 255u, "opaque palette entry draws red");
    CHECK(img && (img->rgba[101 * 480 + 100] & 0xFFFFFF) == 255u && (img->rgba[101 * 480 + 101] & 0xFFFFFF) == bg, "second texture row is mirrored as expected");

    // 3. alpha blend: a half-transparent white sprite over the background
    put_vertex_plain(0x5000, 255, 255, 255, 128, 200, 200);
    put_vertex_plain(0x500C, 255, 255, 255, 128, 210, 210);
    regs[0x1E] = 0;
    d.vtype = 0x80011C; d.vaddr = 0x5000; d.vertex_size = GeAnalyzer::vertex_size(d.vtype); d.tex_addr = 0;
    sr.draw(regs, d);
    img = sr.image(0x88000);
    const std::uint32_t px = img ? img->rgba[205 * 480 + 205] : 0;
    CHECK((px & 0xFF) >= 130 && (px & 0xFF) <= 133 && ((px >> 8) & 0xFF) >= 137 && ((px >> 8) & 0xFF) <= 139, "blend 50% white over the background gives about (132,138,143)");

    // 4. triangle coverage
    put_vertex_plain(0x6000, 0, 255, 0, 255, 300, 100);
    put_vertex_plain(0x600C, 0, 255, 0, 255, 320, 100);
    put_vertex_plain(0x6018, 0, 255, 0, 255, 300, 120);
    regs[0x21] = 0; regs[0x22] = 0;
    d.prim_type = 3; d.count = 3; d.vaddr = 0x6000;
    sr.draw(regs, d);
    img = sr.image(0x88000);
    CHECK(img && ((img->rgba[102 * 480 + 302] >> 8) & 0xFF) == 255, "pixel inside the triangle is filled");
    CHECK(img && ((img->rgba[118 * 480 + 318] >> 8) & 0xFF) != 255, "pixel outside the triangle is untouched");

    // 5. PNG file
    const std::string path = "/tmp/type0_soft_test.png";
    CHECK(GeSoftRenderer::write_png(path, *img), "PNG written");
    std::FILE *f = std::fopen(path.c_str(), "rb");
    std::uint8_t sig[8] = {};
    if (f) { CHECK(std::fread(sig, 1, 8, f) == 8, "PNG readable"); std::fclose(f); }
    CHECK(sig[0] == 0x89 && sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G', "PNG signature");
}

static void test_soft_renderer_swizzle() {
    // 32 x 16 texels, 8-bit palette indices, drawn 1:1; the swizzled copy must render identically to the linear one.
    std::map<std::uint32_t, std::uint8_t> bytes;
    auto idx = [](int x, int y) { return static_cast<std::uint8_t>((x * 7 + y * 13) & 0xFF); };
    const std::uint32_t kStride = 32, kH = 16, kRowBlocks = kStride / 16;
    for (std::uint32_t y = 0; y < kH; ++y) {
        for (std::uint32_t x = 0; x < kStride; ++x) {
            bytes[0x2000 + y * kStride + x] = idx(static_cast<int>(x), static_cast<int>(y));
            const std::uint32_t off = ((y / 8) * kRowBlocks + x / 16) * 128 + (y % 8) * 16 + x % 16;
            bytes[0x6000 + off] = idx(static_cast<int>(x), static_cast<int>(y));
        }
    }
    for (std::uint32_t i = 0; i < 256; ++i) { // palette: entry i = (i, 255 - i, 0, 255)
        bytes[0x3000 + i * 4] = static_cast<std::uint8_t>(i);
        bytes[0x3000 + i * 4 + 1] = static_cast<std::uint8_t>(255 - i);
        bytes[0x3000 + i * 4 + 2] = 0;
        bytes[0x3000 + i * 4 + 3] = 255;
    }
    auto put16 = [&](std::uint32_t a, int v) { bytes[a] = static_cast<std::uint8_t>(v & 0xFF); bytes[a + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF); };
    auto vertex = [&](std::uint32_t a, int u, int v, int x, int y) {
        put16(a, u); put16(a + 2, v);
        bytes[a + 4] = 255; bytes[a + 5] = 255; bytes[a + 6] = 255; bytes[a + 7] = 255;
        put16(a + 8, x); put16(a + 10, y); put16(a + 12, 0); put16(a + 14, 0);
    };
    vertex(0x4000, 0, 0, 0, 0);
    vertex(0x4010, 32, 16, 32, 16);
    GeAnalyzer::ReadBytes rb = [&](std::uint32_t a, std::uint8_t *dst, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            auto it = bytes.find(a + static_cast<std::uint32_t>(i));
            if (it == bytes.end()) return false;
            dst[i] = it->second;
        }
        return true;
    };
    GeSoftRenderer sr(rb);
    std::uint32_t regs[256]{};
    regs[0x1E] = 1; regs[0xC3] = 5; regs[0xB8] = 0x405; regs[0xA8] = kStride; regs[0xB0] = 0x3000;
    regs[0xC5] = 0x00FF03; regs[0xC4] = 32; regs[0xC9] = 0x100; regs[0xC7] = 0x101;
    GeDraw d;
    d.prim_type = 6; d.count = 2; d.vtype = 0x80011E; d.vaddr = 0x4000; d.vertex_size = GeAnalyzer::vertex_size(d.vtype);
    d.fb_addr = 1; d.tex_addr = 0x2000;
    sr.draw(regs, d);                                  // linear texture into buffer 1
    regs[0xC2] = 1; d.fb_addr = 2; d.tex_addr = 0x6000;
    sr.draw(regs, d);                                  // swizzled copy into buffer 2
    const SoftImage *lin = sr.image(1), *swz = sr.image(2);
    bool ok_linear = lin != nullptr, same = lin != nullptr && swz != nullptr;
    for (int y = 0; ok_linear && y < 16; ++y) {
        for (int x = 0; x < 32; ++x) {
            const std::uint32_t expect = idx(x, y) | ((255u - idx(x, y)) << 8);
            if ((lin->rgba[static_cast<std::size_t>(y) * 480 + x] & 0xFFFFFF) != expect) ok_linear = false;
            if (same && lin->rgba[static_cast<std::size_t>(y) * 480 + x] != swz->rgba[static_cast<std::size_t>(y) * 480 + x]) same = false;
        }
    }
    CHECK(ok_linear, "linear 8-bit palette texture renders every texel with the right palette entry");
    CHECK(same, "a swizzled copy of the texture renders identically to the linear one");
    CHECK(sr.notes.count("swizzled texture (not decoded)") == 0, "swizzled textures are no longer reported as undecoded");
}

int main() {
    test_priority_and_fifo();
    test_delay_and_idle();
    test_semaphore_block_signal_preempt();
    test_semaphore_timeout_and_delete();
    test_sleep_wakeup();
    test_semaphore_fifo_needs();
    test_mutex();
    test_event_flags();
    test_disc_parse_and_read();
    test_disc_rejects_bad_input();
    test_raw_sectors_beyond_4gib();
    test_ge_analyzer();
    test_soft_renderer();
    test_soft_renderer_swizzle();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::puts("all type0 host tests passed");
    return 0;
}
