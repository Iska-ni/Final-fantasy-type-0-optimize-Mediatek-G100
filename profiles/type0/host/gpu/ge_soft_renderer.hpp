#pragma once
// Minimal software renderer for the 2D ("through mode") draws seen at the start of Type-0: sprites and
// triangles with direct-colour or palette textures, vertex colour modulation, alpha test and alpha blending.
// It exists to LOOK at what the game draws (PNG screenshots) and to prototype the state-to-draw mapping that the
// Vulkan renderer will need. It is not a PSP GPU emulator: anything outside the list below is counted and skipped.
//
// Supported: through-mode vertices (16-bit or float positions, u8/u16/float texture coordinates in texels,
// 8888/565/5551/4444 colours), sprites, triangles/strips/fans, clear mode, scissor, nearest sampling, wrap/clamp,
// texture formats 565/5551/4444/8888 and palette 4/8/16/32-bit (palette formats 565/5551/4444/8888),
// texture functions modulate/decal/replace, alpha test, blending with the source/destination factors listed in the .cpp.
// Swizzled textures use the 16-byte x 8-row block layout (command 0xC2 bit 0).
// Not supported: 3D transform, indexed vertices, DXT, depth/stencil, lighting, fog, dithering.
#include "ge_analyzer.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace type0 {

struct SoftImage {
    int width{480};
    int height{272};
    std::vector<std::uint32_t> rgba; // byte order in memory: R, G, B, A
    SoftImage() : rgba(static_cast<std::size_t>(480) * 272, 0xFF000000u) {}
};

class GeSoftRenderer {
public:
    explicit GeSoftRenderer(GeAnalyzer::ReadBytes read_bytes) : read_bytes_(std::move(read_bytes)) {}

    void draw(const std::uint32_t *regs, const GeDraw &d);
    void frame_end();                                   // drops per-frame texture caches
    const SoftImage *image(std::uint32_t fb_key) const; // buffer drawn into with this frame-buffer key
    std::uint32_t last_fb_key() const { return last_fb_; }

    static bool write_png(const std::string &path, const SoftImage &img);

    // counters of things that were skipped or approximated
    std::map<std::string, std::uint64_t> notes;

private:
    struct Vtx {
        float x{}, y{}, u{}, v{};
        std::uint8_t c[4]{255, 255, 255, 255};
    };
    struct Tex {
        bool valid{};
        std::vector<std::uint8_t> data;
        std::vector<std::uint32_t> clut;
        std::uint32_t w{}, h{}, stride{}, format{}, clut_shift{}, clut_mask{}, clut_start{}, clut_format{};
        bool swizzled{};
    };
    bool fetch_vertices(const GeDraw &d, std::vector<Vtx> &out);
    bool load_texture(const std::uint32_t *regs, const GeDraw &d, Tex &t);
    std::uint32_t texel(const Tex &t, int x, int y) const;
    void fragment(SoftImage &img, int x, int y, std::uint8_t src[4], const std::uint32_t *regs);
    void sprite(SoftImage &img, const std::uint32_t *regs, const Vtx &a, const Vtx &b, bool tex_on, const Tex &t, bool clear);
    void triangle(SoftImage &img, const std::uint32_t *regs, const Vtx &a, const Vtx &b, const Vtx &c, bool tex_on, const Tex &t);

    GeAnalyzer::ReadBytes read_bytes_;
    std::map<std::uint32_t, SoftImage> buffers_;
    std::uint32_t last_fb_{};
    std::map<std::string, Tex> tex_cache_;
};

} // namespace type0
