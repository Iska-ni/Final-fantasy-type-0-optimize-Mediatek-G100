#include "ge_soft_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace type0 {

namespace {

std::uint32_t pack(const std::uint8_t c[4]) { return c[0] | (c[1] << 8) | (c[2] << 16) | (static_cast<std::uint32_t>(c[3]) << 24); }

void unpack(std::uint32_t p, std::uint8_t c[4]) {
    c[0] = p & 0xFF;
    c[1] = (p >> 8) & 0xFF;
    c[2] = (p >> 16) & 0xFF;
    c[3] = (p >> 24) & 0xFF;
}

std::uint32_t decode_color(const std::uint8_t *b, std::uint32_t fmt) { // fmt: 0 565, 1 5551, 2 4444, 3 8888
    std::uint8_t c[4];
    if (fmt == 3) {
        c[0] = b[0]; c[1] = b[1]; c[2] = b[2]; c[3] = b[3];
    } else {
        const std::uint32_t v = b[0] | (b[1] << 8);
        auto ex5 = [](std::uint32_t x) { return static_cast<std::uint8_t>((x << 3) | (x >> 2)); };
        auto ex4 = [](std::uint32_t x) { return static_cast<std::uint8_t>(x * 17); };
        if (fmt == 0) { c[0] = ex5(v & 31); c[1] = static_cast<std::uint8_t>(((v >> 5) & 63) << 2 | ((v >> 5) & 63) >> 4); c[2] = ex5((v >> 11) & 31); c[3] = 255; }
        else if (fmt == 1) { c[0] = ex5(v & 31); c[1] = ex5((v >> 5) & 31); c[2] = ex5((v >> 10) & 31); c[3] = (v >> 15) ? 255 : 0; }
        else { c[0] = ex4(v & 15); c[1] = ex4((v >> 4) & 15); c[2] = ex4((v >> 8) & 15); c[3] = ex4((v >> 12) & 15); }
    }
    return pack(c);
}

std::uint32_t crc_table[256];
bool crc_ready = false;
std::uint32_t crc32(const std::uint8_t *p, std::size_t n, std::uint32_t crc = 0) {
    if (!crc_ready) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
        crc_ready = true;
    }
    crc = ~crc;
    for (std::size_t i = 0; i < n; ++i) crc = crc_table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

void put_be32(std::vector<std::uint8_t> &v, std::uint32_t x) {
    for (int i = 3; i >= 0; --i) v.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
}

void png_chunk(std::vector<std::uint8_t> &out, const char *type, const std::vector<std::uint8_t> &data) {
    put_be32(out, static_cast<std::uint32_t>(data.size()));
    std::vector<std::uint8_t> body(type, type + 4);
    body.insert(body.end(), data.begin(), data.end());
    out.insert(out.end(), body.begin(), body.end());
    put_be32(out, crc32(body.data(), body.size()));
}

} // namespace

bool GeSoftRenderer::write_png(const std::string &path, const SoftImage &img) {
    // Uncompressed PNG (stored deflate blocks): large but trivially correct.
    std::vector<std::uint8_t> raw;
    for (int y = 0; y < img.height; ++y) {
        raw.push_back(0); // filter: none
        for (int x = 0; x < img.width; ++x) {
            const std::uint32_t p = img.rgba[static_cast<std::size_t>(y) * img.width + x];
            raw.push_back(p & 0xFF);
            raw.push_back((p >> 8) & 0xFF);
            raw.push_back((p >> 16) & 0xFF);
        }
    }
    std::vector<std::uint8_t> z{0x78, 0x01};
    std::size_t pos = 0;
    while (pos < raw.size()) {
        const std::size_t n = std::min<std::size_t>(65535, raw.size() - pos);
        z.push_back(pos + n == raw.size() ? 1 : 0);
        z.push_back(n & 0xFF);
        z.push_back(n >> 8);
        z.push_back(~n & 0xFF);
        z.push_back((~n >> 8) & 0xFF);
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
    }
    std::uint32_t a = 1, b = 0;
    for (std::uint8_t byte : raw) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    put_be32(z, (b << 16) | a);
    std::vector<std::uint8_t> out{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<std::uint8_t> ihdr;
    put_be32(ihdr, static_cast<std::uint32_t>(img.width));
    put_be32(ihdr, static_cast<std::uint32_t>(img.height));
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
    png_chunk(out, "IHDR", ihdr);
    png_chunk(out, "IDAT", z);
    png_chunk(out, "IEND", {});
    std::FILE *f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) return false;
    const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

const SoftImage *GeSoftRenderer::image(std::uint32_t key) const {
    auto it = buffers_.find(key);
    return it == buffers_.end() ? nullptr : &it->second;
}

void GeSoftRenderer::frame_end() { tex_cache_.clear(); }

bool GeSoftRenderer::fetch_vertices(const GeDraw &d, std::vector<Vtx> &out) {
    const std::uint32_t vt = d.vtype;
    if (d.vertex_size == 0 || d.count == 0 || d.count > 4096) return false;
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(d.vertex_size) * d.count);
    if (!read_bytes_(d.vaddr, buf.data(), buf.size())) return false;
    const std::uint32_t tex = vt & 3u, color = (vt >> 2) & 7u, pos = (vt >> 7) & 3u;
    const std::uint32_t weight_fmt = (vt >> 9) & 3u, weights = ((vt >> 14) & 7u) + 1u, normal = (vt >> 5) & 3u;
    for (std::uint32_t i = 0; i < d.count; ++i) {
        const std::uint8_t *b = &buf[static_cast<std::size_t>(i) * d.vertex_size];
        std::uint32_t off = 0;
        auto at = [&](std::uint32_t bytes, std::uint32_t align) {
            off = (off + align - 1) / align * align;
            const std::uint32_t o = off;
            off += bytes;
            return o;
        };
        Vtx v;
        if (weight_fmt != 0) {
            const std::uint32_t sz = weight_fmt == 1 ? 1u : weight_fmt == 2 ? 2u : 4u;
            (void)at(weights * sz, sz);
        }
        if (tex != 0) {
            const std::uint32_t sz = tex == 1 ? 2u : tex == 2 ? 4u : 8u, o = at(sz, tex == 1 ? 1u : tex == 2 ? 2u : 4u);
            if (tex == 1) { v.u = b[o]; v.v = b[o + 1]; }
            else if (tex == 2) { v.u = static_cast<float>(b[o] | (b[o + 1] << 8)); v.v = static_cast<float>(b[o + 2] | (b[o + 3] << 8)); }
            else { std::memcpy(&v.u, b + o, 4); std::memcpy(&v.v, b + o + 4, 4); }
        }
        if (color >= 4) {
            const std::uint32_t o = at(color == 7 ? 4u : 2u, color == 7 ? 4u : 2u);
            unpack(decode_color(b + o, color == 7 ? 3u : (color == 4 ? 0u : color == 5 ? 1u : 2u)), v.c);
        }
        if (normal != 0) (void)at(normal == 1 ? 3u : normal == 2 ? 6u : 12u, normal == 1 ? 1u : normal == 2 ? 2u : 4u);
        if (pos != 0) {
            const std::uint32_t o = at(pos == 1 ? 3u : pos == 2 ? 6u : 12u, pos == 1 ? 1u : pos == 2 ? 2u : 4u);
            if (pos == 1) { v.x = static_cast<std::int8_t>(b[o]); v.y = static_cast<std::int8_t>(b[o + 1]); }
            else if (pos == 2) { v.x = static_cast<std::int16_t>(b[o] | (b[o + 1] << 8)); v.y = static_cast<std::int16_t>(b[o + 2] | (b[o + 3] << 8)); }
            else { std::memcpy(&v.x, b + o, 4); std::memcpy(&v.y, b + o + 4, 4); }
        }
        out.push_back(v);
    }
    return true;
}

bool GeSoftRenderer::load_texture(const std::uint32_t *regs, const GeDraw &d, Tex &t) {
    t.format = regs[0xC3] & 0xF;
    t.w = 1u << (regs[0xB8] & 0xF);
    t.h = 1u << ((regs[0xB8] >> 8) & 0xF);
    t.stride = regs[0xA8] & 0xFFFF;
    if (t.stride == 0) t.stride = t.w;
    t.swizzled = (regs[0xC2] & 1) != 0;
    char key[96];
    std::snprintf(key, sizeof key, "%08X/%u/%ux%u/%u/%08X/%X/%d", d.tex_addr, t.format, t.w, t.h, t.stride, ((regs[0xB1] & 0xF0000) << 8) | (regs[0xB0] & 0xFFFFFF), regs[0xC5], t.swizzled ? 1 : 0);
    auto it = tex_cache_.find(key);
    if (it != tex_cache_.end()) {
        t = it->second;
        return t.valid;
    }
    std::size_t bytes = 0;
    switch (t.format) {
    case 0: case 1: case 2: bytes = static_cast<std::size_t>(t.stride) * t.h * 2; break;
    case 3: bytes = static_cast<std::size_t>(t.stride) * t.h * 4; break;
    case 4: bytes = static_cast<std::size_t>(t.stride) * t.h / 2; break;
    case 5: bytes = static_cast<std::size_t>(t.stride) * t.h; break;
    case 6: bytes = static_cast<std::size_t>(t.stride) * t.h * 2; break;
    case 7: bytes = static_cast<std::size_t>(t.stride) * t.h * 4; break;
    default: ++notes["texture format not supported"]; tex_cache_[key] = t; return false;
    }
    t.data.resize(bytes);
    if (!read_bytes_(d.tex_addr, t.data.data(), bytes)) {
        ++notes["texture memory unreadable"];
        tex_cache_[key] = t;
        return false;
    }
    if (t.format >= 4) {
        t.clut_format = regs[0xC5] & 3u;
        t.clut_shift = (regs[0xC5] >> 2) & 0x1Fu;
        t.clut_mask = (regs[0xC5] >> 8) & 0xFFu;
        t.clut_start = (regs[0xC5] >> 16) & 0x1Fu;
        const std::uint32_t addr = ((regs[0xB1] & 0x0F0000u) << 8) | (regs[0xB0] & 0xFFFFFFu);
        const std::uint32_t esize = t.clut_format == 3 ? 4u : 2u;
        const std::uint32_t entries = std::min<std::uint32_t>((regs[0xC4] & 0x3Fu) * 8u, 256u);
        std::vector<std::uint8_t> raw(static_cast<std::size_t>(entries) * esize);
        if (!read_bytes_(addr, raw.data(), raw.size())) {
            ++notes["palette memory unreadable"];
            tex_cache_[key] = t;
            return false;
        }
        for (std::uint32_t i = 0; i < entries; ++i) t.clut.push_back(decode_color(&raw[static_cast<std::size_t>(i) * esize], t.clut_format));
    }
    t.valid = true;
    tex_cache_[key] = t;
    return true;
}

std::uint32_t GeSoftRenderer::texel(const Tex &t, int x, int y) const {
    // Bits per texel for each format; palette formats 4/5/6/7 index with 4/8/16/32 bits.
    static const std::uint32_t bits_for[] = {16, 16, 16, 32, 4, 8, 16, 32};
    const std::uint32_t bits = bits_for[t.format & 7];
    // Byte offset (and nibble) of the texel inside the stored data.
    std::size_t byte;
    const std::uint32_t xb = static_cast<std::uint32_t>(x) * bits / 8;
    if (!t.swizzled) {
        byte = static_cast<std::size_t>(y) * (t.stride * bits / 8) + xb;
    } else {
        // 16-byte x 8-row blocks, stored left to right, top to bottom.
        const std::uint32_t row_blocks = (t.stride * bits / 8) / 16;
        byte = (static_cast<std::size_t>(y / 8) * row_blocks + xb / 16) * 128 + static_cast<std::size_t>(y % 8) * 16 + xb % 16;
    }
    if (byte + (bits >= 8 ? bits / 8 : 1) > t.data.size()) return 0;
    std::uint32_t raw = 0;
    switch (t.format) {
    case 0: case 1: case 2: return decode_color(&t.data[byte], t.format);
    case 3: return decode_color(&t.data[byte], 3);
    case 4: raw = (t.data[byte] >> ((x & 1) * 4)) & 0xF; break;
    case 5: raw = t.data[byte]; break;
    case 6: raw = t.data[byte] | (t.data[byte + 1] << 8); break;
    case 7: raw = t.data[byte] | (t.data[byte + 1] << 8); break;
    default: return 0;
    }
    const std::uint32_t entry = (((raw >> t.clut_shift) & t.clut_mask) + t.clut_start * 16u);
    return entry < t.clut.size() ? t.clut[entry] : 0u;
}

void GeSoftRenderer::fragment(SoftImage &img, int x, int y, std::uint8_t s[4], const std::uint32_t *regs) {
    if (x < 0 || y < 0 || x >= img.width || y >= img.height) return;
    // scissor (command 0xD4 = x1 | y1 << 10, 0xD5 = x2 | y2 << 10)
    const int sx1 = regs[0xD4] & 0x3FF, sy1 = (regs[0xD4] >> 10) & 0x3FF, sx2 = regs[0xD5] & 0x3FF, sy2 = (regs[0xD5] >> 10) & 0x3FF;
    if (regs[0xD5] != 0 && (x < sx1 || y < sy1 || x > sx2 || y > sy2)) return;
    if (regs[0x22] & 1) { // alpha test: func in the low byte, reference in bits 8-15
        const std::uint32_t func = regs[0xDB] & 0xFF, ref = (regs[0xDB] >> 8) & 0xFF;
        bool pass = true;
        switch (func) {
        case 0: pass = false; break;
        case 1: pass = true; break;
        case 2: pass = s[3] == ref; break;
        case 3: pass = s[3] != ref; break;
        case 4: pass = s[3] < ref; break;
        case 5: pass = s[3] <= ref; break;
        case 6: pass = s[3] > ref; break;
        case 7: pass = s[3] >= ref; break;
        default: ++notes["alpha test function unknown"]; break;
        }
        if (!pass) return;
    }
    std::uint32_t &dst = img.rgba[static_cast<std::size_t>(y) * img.width + x];
    if (regs[0x21] & 1) { // blending
        const std::uint32_t mode = regs[0xDF], sf = mode & 0xF, df = (mode >> 4) & 0xF, op = (mode >> 8) & 7;
        if (op != 0) ++notes["blend operation other than add"];
        std::uint8_t d[4];
        unpack(dst, d);
        auto factor = [&](std::uint32_t f, bool is_src, int ch) -> float {
            switch (f) {
            case 0: return (is_src ? d[ch] : s[ch]) / 255.0f;
            case 1: return 1.0f - (is_src ? d[ch] : s[ch]) / 255.0f;
            case 2: return s[3] / 255.0f;
            case 3: return 1.0f - s[3] / 255.0f;
            case 4: return d[3] / 255.0f;
            case 5: return 1.0f - d[3] / 255.0f;
            case 10: {
                const std::uint32_t fix = regs[is_src ? 0xE0 : 0xE1];
                return ((fix >> (8 * ch)) & 0xFF) / 255.0f;
            }
            default: ++notes["blend factor unknown"]; return is_src ? s[3] / 255.0f : 1.0f - s[3] / 255.0f;
            }
        };
        std::uint8_t o[4];
        for (int ch = 0; ch < 3; ++ch) o[ch] = static_cast<std::uint8_t>(std::clamp(s[ch] * factor(sf, true, ch) + d[ch] * factor(df, false, ch), 0.0f, 255.0f));
        o[3] = d[3];
        dst = pack(o);
    } else {
        dst = pack(s);
        dst |= 0xFF000000u;
    }
}

void GeSoftRenderer::sprite(SoftImage &img, const std::uint32_t *regs, const Vtx &a, const Vtx &b, bool tex_on, const Tex &t, bool clear) {
    const int x0 = static_cast<int>(std::floor(std::min(a.x, b.x))), x1 = static_cast<int>(std::ceil(std::max(a.x, b.x)));
    const int y0 = static_cast<int>(std::floor(std::min(a.y, b.y))), y1 = static_cast<int>(std::ceil(std::max(a.y, b.y)));
    const float w = b.x - a.x, h = b.y - a.y;
    const std::uint32_t wrap = regs[0xC7];
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            if (x < 0 || y < 0 || x >= img.width || y >= img.height) continue;
            std::uint8_t col[4] = {b.c[0], b.c[1], b.c[2], b.c[3]};
            if (clear) {
                std::uint32_t &dst = img.rgba[static_cast<std::size_t>(y) * img.width + x];
                std::uint8_t d[4];
                unpack(dst, d);
                if (regs[0xD3] & 0x100) { d[0] = col[0]; d[1] = col[1]; d[2] = col[2]; }
                if (regs[0xD3] & 0x200) d[3] = col[3];
                dst = pack(d);
                continue;
            }
            if (tex_on) {
                const float fx = w == 0 ? 0.0f : (x + 0.5f - a.x) / w, fy = h == 0 ? 0.0f : (y + 0.5f - a.y) / h;
                int tu = static_cast<int>(std::floor(a.u + (b.u - a.u) * fx)), tv = static_cast<int>(std::floor(a.v + (b.v - a.v) * fy));
                if (wrap & 1) tu = std::clamp(tu, 0, static_cast<int>(t.w) - 1); else tu = static_cast<int>(static_cast<std::uint32_t>(tu) & (t.w - 1));
                if (wrap & 0x100) tv = std::clamp(tv, 0, static_cast<int>(t.h) - 1); else tv = static_cast<int>(static_cast<std::uint32_t>(tv) & (t.h - 1));
                std::uint8_t tx[4];
                unpack(texel(t, tu, tv), tx);
                const std::uint32_t func = regs[0xC9] & 7u;
                const bool use_alpha = (regs[0xC9] & 0x100) != 0;
                if (func == 0) { // modulate
                    for (int c = 0; c < 3; ++c) col[c] = static_cast<std::uint8_t>(tx[c] * col[c] / 255);
                    col[3] = use_alpha ? static_cast<std::uint8_t>(tx[3] * col[3] / 255) : col[3];
                } else if (func == 3) { // replace
                    for (int c = 0; c < 3; ++c) col[c] = tx[c];
                    if (use_alpha) col[3] = tx[3];
                } else { // decal and others approximated as replace of colour
                    if (func != 1) ++notes["texture function approximated"];
                    for (int c = 0; c < 3; ++c) col[c] = tx[c];
                    col[3] = use_alpha ? static_cast<std::uint8_t>(tx[3] * col[3] / 255) : col[3];
                }
            }
            fragment(img, x, y, col, regs);
        }
    }
}

void GeSoftRenderer::triangle(SoftImage &img, const std::uint32_t *regs, const Vtx &a, const Vtx &b, const Vtx &c, bool tex_on, const Tex &t) {
    const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (area == 0) return;
    const int minx = static_cast<int>(std::floor(std::min({a.x, b.x, c.x}))), maxx = static_cast<int>(std::ceil(std::max({a.x, b.x, c.x})));
    const int miny = static_cast<int>(std::floor(std::min({a.y, b.y, c.y}))), maxy = static_cast<int>(std::ceil(std::max({a.y, b.y, c.y})));
    const std::uint32_t wrap = regs[0xC7];
    for (int y = std::max(miny, 0); y < std::min(maxy, img.height); ++y) {
        for (int x = std::max(minx, 0); x < std::min(maxx, img.width); ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            float w0 = ((b.x - px) * (c.y - py) - (b.y - py) * (c.x - px)) / area;
            float w1 = ((c.x - px) * (a.y - py) - (c.y - py) * (a.x - px)) / area;
            float w2 = 1.0f - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            std::uint8_t col[4];
            for (int ch = 0; ch < 4; ++ch) col[ch] = static_cast<std::uint8_t>(std::clamp(a.c[ch] * w0 + b.c[ch] * w1 + c.c[ch] * w2, 0.0f, 255.0f));
            if (tex_on) {
                int tu = static_cast<int>(std::floor(a.u * w0 + b.u * w1 + c.u * w2)), tv = static_cast<int>(std::floor(a.v * w0 + b.v * w1 + c.v * w2));
                if (wrap & 1) tu = std::clamp(tu, 0, static_cast<int>(t.w) - 1); else tu = static_cast<int>(static_cast<std::uint32_t>(tu) & (t.w - 1));
                if (wrap & 0x100) tv = std::clamp(tv, 0, static_cast<int>(t.h) - 1); else tv = static_cast<int>(static_cast<std::uint32_t>(tv) & (t.h - 1));
                std::uint8_t tx[4];
                unpack(texel(t, tu, tv), tx);
                const bool use_alpha = (regs[0xC9] & 0x100) != 0;
                if ((regs[0xC9] & 7u) == 0) {
                    for (int ch = 0; ch < 3; ++ch) col[ch] = static_cast<std::uint8_t>(tx[ch] * col[ch] / 255);
                    col[3] = use_alpha ? static_cast<std::uint8_t>(tx[3] * col[3] / 255) : col[3];
                } else {
                    for (int ch = 0; ch < 3; ++ch) col[ch] = tx[ch];
                    if (use_alpha) col[3] = tx[3];
                }
            }
            fragment(img, x, y, col, regs);
        }
    }
}

void GeSoftRenderer::draw(const std::uint32_t *regs, const GeDraw &d) {
    if (!(d.vtype & (1u << 23))) { ++notes["draw with 3D transform (skipped)"]; return; }
    if ((d.vtype >> 11) & 3u) { ++notes["indexed vertices (skipped)"]; return; }
    std::vector<Vtx> v;
    if (!fetch_vertices(d, v)) { ++notes["vertex memory unreadable (skipped)"]; return; }
    const std::uint32_t key = d.fb_addr;
    last_fb_ = key;
    SoftImage &img = buffers_[key];
    const bool clear = (regs[0xD3] & 1) != 0;
    const bool tex_on = !clear && (d.vtype & 3u) != 0 && (regs[0x1E] & 1) != 0;
    Tex t;
    if (tex_on && !load_texture(regs, d, t)) return;
    if (d.prim_type == 6) {
        for (std::size_t i = 0; i + 1 < v.size(); i += 2) sprite(img, regs, v[i], v[i + 1], tex_on, t, clear);
    } else if (d.prim_type == 3) {
        for (std::size_t i = 0; i + 2 < v.size(); i += 3) triangle(img, regs, v[i], v[i + 1], v[i + 2], tex_on, t);
    } else if (d.prim_type == 4) {
        for (std::size_t i = 0; i + 2 < v.size(); ++i) triangle(img, regs, v[i], v[i + 1], v[i + 2], tex_on, t);
    } else if (d.prim_type == 5) {
        for (std::size_t i = 1; i + 1 < v.size(); ++i) triangle(img, regs, v[0], v[i], v[i + 1], tex_on, t);
    } else {
        ++notes["points/lines (skipped)"];
    }
}

} // namespace type0
