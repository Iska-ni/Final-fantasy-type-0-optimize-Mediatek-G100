#pragma once
// Reads PSP graphics-engine (GE) command lists and reports what they would draw. It does NOT render.
//
// Command numbers and parameter layouts are from memory of the GE command set and are UNVERIFIED as a
// whole; the ones used here were cross-checked against real lists captured from the game (matrix upload
// sizes, screen offsets 2048-240 / 2048-136, sprite primitive counts, texture size and CLUT set-up).
//   0x01 VADDR  0x02 IADDR  0x04 PRIM  0x08 JUMP  0x0C END  0x0E SIGNAL  0x0F FINISH
//   0x10 BASE   0x12 VERTEXTYPE
//   0x9C/0x9D frame buffer address/width   0xD2 frame buffer pixel format   0xD3 clear mode
//   0xA0/0xA8 texture address/width   0xB8 texture size   0xC3 texture format
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace type0 {

struct GeDraw {
    std::uint32_t frame{};
    std::uint64_t time_us{};
    std::uint32_t prim_type{};   // 0 points 1 lines 2 line strip 3 triangles 4 triangle strip 5 triangle fan 6 sprites
    std::uint32_t count{};
    std::uint32_t vtype{};
    std::uint32_t vaddr{};
    std::uint32_t iaddr{};
    std::uint32_t tex_addr{};
    std::uint32_t tex_format{};
    std::uint32_t tex_size{};
    std::uint32_t tex_width{};
    std::uint32_t fb_addr{};
    bool clear{};
    std::uint32_t vertex_size{};
    std::string first_vertices; // decoded text of up to two vertices, when not indexed
};

struct GeSecondStats {
    std::uint32_t frames{};
    std::uint32_t draws{};
    std::uint32_t sprites{};
    std::uint32_t triangles{};
    std::uint32_t lines_points{};
    std::uint32_t clears{};
    std::uint64_t vertices{};
    std::set<std::uint64_t> textures; // address | format << 40
};

struct GeSampleFrame {
    std::uint32_t frame{};
    std::uint64_t time_us{};
    std::vector<GeDraw> draws;
};

// A distinct combination of non-zero state registers seen at draw time (ranges 0x14-0x2F, 0x50-0x5F, 0xC0-0xE9).
struct GeStateCombo {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> regs; // (command, parameter)
    std::uint64_t draws{};
    std::string example; // first draw that used it
};

class GeAnalyzer {
public:
    using Read32 = std::function<std::optional<std::uint32_t>(std::uint32_t)>;
    using ReadBytes = std::function<bool(std::uint32_t, std::uint8_t *, std::size_t)>;
    // Called for every PRIM with the full register file; used by the software renderer.
    using DrawHook = std::function<void(const std::uint32_t *regs, const struct GeDraw &draw)>;

    struct Cursor {
        std::uint32_t next{};
        bool done{};
    };
    struct Trigger {
        std::uint32_t op{};     // 0x0E SIGNAL or 0x0F FINISH
        std::uint32_t param{};
    };

    // Processes new words of one list: from cursor.next up to `stall` (0 = until END). Follows JUMP.
    // Returns the number of words processed. Cursor, state and statistics are updated.
    std::uint32_t run(const Read32 &read32, const ReadBytes &read_bytes, Cursor &cursor, std::uint32_t stall,
        std::uint64_t now_us, std::vector<Trigger> &triggers, std::vector<std::uint32_t> *record = nullptr);

    void set_draw_hook(DrawHook hook) { draw_hook_ = std::move(hook); }
    // Called at every FINISH with the index of the frame that just ended.
    using FrameHook = std::function<void(std::uint32_t frame)>;
    void set_frame_hook(FrameHook hook) { frame_hook_ = std::move(hook); }
    void set_sample_frames(std::set<std::uint32_t> frames) { sample_wanted_ = std::move(frames); }
    std::uint32_t frames() const { return frame_; }
    const std::map<std::uint32_t, std::uint64_t> &command_counts() const { return command_counts_; }
    const std::map<std::uint32_t, GeSecondStats> &per_second() const { return per_second_; }
    const std::vector<GeSampleFrame> &samples() const { return samples_; }
    const std::vector<GeStateCombo> &state_combos() const { return combos_; }
    std::uint32_t reg(std::uint32_t cmd) const { return reg_[cmd & 0xFF]; }

    static std::uint32_t vertex_size(std::uint32_t vtype);
    static std::string describe_vertex(std::uint32_t vtype, const std::uint8_t *bytes);

private:
    void draw(std::uint32_t param, std::uint64_t now_us, const ReadBytes &read_bytes);

    std::uint32_t reg_[256]{};
    std::uint32_t frame_{};
    std::vector<GeDraw> frame_draws_;
    std::map<std::uint32_t, std::uint64_t> command_counts_;
    std::map<std::uint32_t, GeSecondStats> per_second_;
    std::set<std::uint32_t> sample_wanted_{3, 100, 400, 800};
    std::vector<GeSampleFrame> samples_;
    DrawHook draw_hook_;
    FrameHook frame_hook_;
    std::vector<GeStateCombo> combos_;
    std::map<std::uint64_t, std::size_t> combo_index_;
};

} // namespace type0
