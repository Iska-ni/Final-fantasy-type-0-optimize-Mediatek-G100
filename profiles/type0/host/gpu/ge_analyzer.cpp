#include "ge_analyzer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace type0 {

namespace {

std::uint32_t mask(std::uint32_t a) { return a & 0x0FFFFFFFu; } // folds the cached/uncached/kernel mirrors

std::uint32_t align_up(std::uint32_t v, std::uint32_t a) { return a == 0 ? v : (v + a - 1) / a * a; }

} // namespace

std::uint32_t GeAnalyzer::vertex_size(std::uint32_t vtype) {
    const std::uint32_t tex = vtype & 3u, color = (vtype >> 2) & 7u, normal = (vtype >> 5) & 3u, pos = (vtype >> 7) & 3u;
    const std::uint32_t weight_fmt = (vtype >> 9) & 3u, weights = ((vtype >> 14) & 7u) + 1u;
    std::uint32_t size = 0, max_align = 1;
    auto add = [&](std::uint32_t bytes, std::uint32_t align) {
        size = align_up(size, align) + bytes;
        max_align = std::max(max_align, align);
    };
    if (weight_fmt != 0) add(weights * (weight_fmt == 1 ? 1u : weight_fmt == 2 ? 2u : 4u), weight_fmt == 1 ? 1u : weight_fmt == 2 ? 2u : 4u);
    if (tex != 0) add(tex == 1 ? 2u : tex == 2 ? 4u : 8u, tex == 1 ? 1u : tex == 2 ? 2u : 4u);
    if (color >= 4) add(color == 7 ? 4u : 2u, color == 7 ? 4u : 2u);
    if (normal != 0) add(normal == 1 ? 3u : normal == 2 ? 6u : 12u, normal == 1 ? 1u : normal == 2 ? 2u : 4u);
    if (pos != 0) add(pos == 1 ? 3u : pos == 2 ? 6u : 12u, pos == 1 ? 1u : pos == 2 ? 2u : 4u);
    return align_up(size, max_align);
}

std::string GeAnalyzer::describe_vertex(std::uint32_t vtype, const std::uint8_t *b) {
    const std::uint32_t tex = vtype & 3u, color = (vtype >> 2) & 7u, normal = (vtype >> 5) & 3u, pos = (vtype >> 7) & 3u;
    const std::uint32_t weight_fmt = (vtype >> 9) & 3u, weights = ((vtype >> 14) & 7u) + 1u;
    std::uint32_t off = 0;
    std::string out;
    char buf[96];
    auto rd = [&](std::uint32_t bytes, std::uint32_t align) {
        off = align_up(off, align);
        const std::uint32_t at = off;
        off += bytes;
        return at;
    };
    auto f32 = [&](std::uint32_t at) {
        float f;
        std::memcpy(&f, b + at, 4);
        return f;
    };
    auto s16 = [&](std::uint32_t at) { return static_cast<std::int16_t>(b[at] | (b[at + 1] << 8)); };
    if (weight_fmt != 0) {
        const std::uint32_t sz = weight_fmt == 1 ? 1u : weight_fmt == 2 ? 2u : 4u;
        (void)rd(weights * sz, sz);
        out += "weights ";
    }
    if (tex != 0) {
        const std::uint32_t sz = tex == 1 ? 2u : tex == 2 ? 4u : 8u;
        const std::uint32_t at = rd(sz, tex == 1 ? 1u : tex == 2 ? 2u : 4u);
        if (tex == 1) std::snprintf(buf, sizeof buf, "uv(%u,%u) ", b[at], b[at + 1]);
        else if (tex == 2) std::snprintf(buf, sizeof buf, "uv(%u,%u) ", static_cast<unsigned>(b[at] | (b[at + 1] << 8)), static_cast<unsigned>(b[at + 2] | (b[at + 3] << 8)));
        else std::snprintf(buf, sizeof buf, "uv(%.3f,%.3f) ", f32(at), f32(at + 4));
        out += buf;
    }
    if (color >= 4) {
        const std::uint32_t at = rd(color == 7 ? 4u : 2u, color == 7 ? 4u : 2u);
        if (color == 7) std::snprintf(buf, sizeof buf, "rgba(%u,%u,%u,%u) ", b[at], b[at + 1], b[at + 2], b[at + 3]);
        else std::snprintf(buf, sizeof buf, "color16(0x%02X%02X) ", b[at + 1], b[at]);
        out += buf;
    }
    if (normal != 0) {
        (void)rd(normal == 1 ? 3u : normal == 2 ? 6u : 12u, normal == 1 ? 1u : normal == 2 ? 2u : 4u);
        out += "normal ";
    }
    if (pos != 0) {
        const std::uint32_t at = rd(pos == 1 ? 3u : pos == 2 ? 6u : 12u, pos == 1 ? 1u : pos == 2 ? 2u : 4u);
        if (pos == 1) std::snprintf(buf, sizeof buf, "pos8(%d,%d,%d)", static_cast<std::int8_t>(b[at]), static_cast<std::int8_t>(b[at + 1]), static_cast<std::int8_t>(b[at + 2]));
        else if (pos == 2) std::snprintf(buf, sizeof buf, "pos16(%d,%d,%d)", s16(at), s16(at + 2), s16(at + 4));
        else std::snprintf(buf, sizeof buf, "pos(%.2f,%.2f,%.2f)", f32(at), f32(at + 4), f32(at + 8));
        out += buf;
    }
    return out;
}

void GeAnalyzer::draw(std::uint32_t param, std::uint64_t now_us, const ReadBytes &read_bytes) {
    GeDraw d;
    d.frame = frame_;
    d.time_us = now_us;
    d.prim_type = (param >> 16) & 7u;
    d.count = param & 0xFFFFu;
    d.vtype = reg_[0x12];
    d.vaddr = ((reg_[0x10] << 8) & 0x0F000000u) | (reg_[0x01] & 0x00FFFFFFu);
    d.iaddr = ((reg_[0x10] << 8) & 0x0F000000u) | (reg_[0x02] & 0x00FFFFFFu);
    d.tex_addr = ((reg_[0xA8] & 0x0F0000u) << 8) | (reg_[0xA0] & 0xFFFFFFu);
    d.tex_width = reg_[0xA8] & 0xFFFFu;
    d.tex_size = reg_[0xB8];
    d.tex_format = reg_[0xC3] & 0xFu;
    d.fb_addr = ((reg_[0x9D] & 0xFF0000u) << 8) | (reg_[0x9C] & 0xFFFFFFu);
    d.clear = (reg_[0xD3] & 1u) != 0;
    d.vertex_size = vertex_size(d.vtype);
    if (((d.vtype >> 11) & 3u) == 0 && d.vertex_size != 0 && d.count != 0 && read_bytes) {
        std::uint8_t bytes[64 * 2]{};
        const std::uint32_t n = std::min<std::uint32_t>(d.count, 2u);
        if (d.vertex_size <= 64 && read_bytes(d.vaddr, bytes, static_cast<std::size_t>(d.vertex_size) * n)) {
            for (std::uint32_t i = 0; i < n; ++i) {
                if (i) d.first_vertices += " | ";
                d.first_vertices += describe_vertex(d.vtype, bytes + i * d.vertex_size);
            }
        }
    }
    {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> regs;
        std::uint64_t hash = 1469598103934665603ull;
        auto take = [&](std::uint32_t lo, std::uint32_t hi) {
            for (std::uint32_t cmd = lo; cmd <= hi; ++cmd) {
                if (reg_[cmd] == 0) continue;
                regs.push_back({cmd, reg_[cmd]});
                hash = (hash ^ (static_cast<std::uint64_t>(cmd) << 32 | reg_[cmd])) * 1099511628211ull;
            }
        };
        take(0x14, 0x2F);
        take(0x50, 0x5F);
        take(0xC0, 0xE9);
        auto it = combo_index_.find(hash);
        if (it == combo_index_.end() && combos_.size() < 48) {
            combo_index_[hash] = combos_.size();
            GeStateCombo sc;
            sc.regs = regs;
            char b[120];
            std::snprintf(b, sizeof b, "%s x%u vtype=0x%06X", d.prim_type == 6 ? "sprites" : d.prim_type >= 3 ? "triangles" : "lines/points", d.count, d.vtype);
            sc.example = b;
            sc.draws = 1;
            combos_.push_back(sc);
        } else if (it != combo_index_.end()) {
            ++combos_[it->second].draws;
        }
    }
    auto &sec = per_second_[static_cast<std::uint32_t>(now_us / 1'000'000u)];
    ++sec.draws;
    sec.vertices += d.count;
    if (d.prim_type == 6) ++sec.sprites;
    else if (d.prim_type >= 3) ++sec.triangles;
    else ++sec.lines_points;
    if (d.clear) ++sec.clears;
    if ((d.vtype & 3u) != 0) sec.textures.insert(static_cast<std::uint64_t>(d.tex_addr) | (static_cast<std::uint64_t>(d.tex_format) << 40));
    if (draw_hook_) draw_hook_(reg_, d);
    frame_draws_.push_back(std::move(d));
}

std::uint32_t GeAnalyzer::run(const Read32 &read32, const ReadBytes &read_bytes, Cursor &cur, std::uint32_t stall,
    std::uint64_t now_us, std::vector<Trigger> &triggers, std::vector<std::uint32_t> *record) {
    std::uint32_t words = 0;
    const std::uint32_t kLimit = 400000;
    for (std::uint32_t a = cur.next; words < kLimit; a += 4) {
        if (stall != 0 && mask(a) >= mask(stall)) {
            cur.next = a;
            return words;
        }
        const auto w = read32(a);
        if (!w) {
            cur.next = a;
            return words;
        }
        const std::uint32_t op = *w >> 24, param = *w & 0xFFFFFFu;
        ++words;
        ++command_counts_[op];
        if (record != nullptr && record->size() < 400) record->push_back(*w);
        reg_[op] = param;
        cur.next = a + 4;
        if (op == 0x08) { // JUMP: continues at BASE | param
            const std::uint32_t target = ((reg_[0x10] << 8) & 0x0F000000u) | (param & 0x00FFFFFCu);
            a = target - 4;
            cur.next = target;
        } else if (op == 0x04) {
            draw(param, now_us, read_bytes);
        } else if (op == 0x0E) {
            triggers.push_back({op, param});
        } else if (op == 0x0F) {
            triggers.push_back({op, param});
            auto &sec = per_second_[static_cast<std::uint32_t>(now_us / 1'000'000u)];
            ++sec.frames;
            if (sample_wanted_.count(frame_) != 0) samples_.push_back({frame_, now_us, frame_draws_});
            if (frame_hook_) frame_hook_(frame_);
            ++frame_;
            frame_draws_.clear();
        } else if (op == 0x0C) {
            cur.done = true;
            return words;
        }
    }
    return words;
}

} // namespace type0
