#include "disc_image.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <vector>

namespace type0 {

FileSource::FileSource(const std::string &path) {
    file_ = std::fopen(path.c_str(), "rb");
    if (file_ != nullptr) {
        std::fseek(file_, 0, SEEK_END);
        size_ = static_cast<std::uint64_t>(ftello(file_));
    }
}

FileSource::~FileSource() {
    if (file_ != nullptr) std::fclose(file_);
}

std::size_t FileSource::read(std::uint64_t offset, void *dst, std::size_t len) const {
    if (file_ == nullptr || offset >= size_) return 0;
    len = static_cast<std::size_t>(std::min<std::uint64_t>(len, size_ - offset));
    if (fseeko(file_, static_cast<off_t>(offset), SEEK_SET) != 0) return 0;
    return std::fread(dst, 1, len, file_);
}

namespace {

std::uint32_t u32le(const std::uint8_t *p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::string upper(std::string s) {
    for (auto &c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const char *p, std::size_t n) {
    std::string s(p, n);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
    return s;
}

} // namespace

std::unique_ptr<DiscImage> DiscImage::open(std::shared_ptr<ByteSource> source, std::string *error) {
    auto fail = [&](const char *msg) -> std::unique_ptr<DiscImage> {
        if (error != nullptr) *error = msg;
        return nullptr;
    };
    std::uint8_t magic[4]{};
    if (source->read(0, magic, 4) == 4 && (std::memcmp(magic, "CISO", 4) == 0 || std::memcmp(magic, "ZISO", 4) == 0)) {
        return fail("compressed CSO/ZSO image: provide a plain ISO");
    }
    std::vector<std::uint8_t> pvd(kSectorSize);
    if (source->read(16ull * kSectorSize, pvd.data(), kSectorSize) != kSectorSize || pvd[0] != 1 ||
        std::memcmp(&pvd[1], "CD001", 5) != 0) {
        return fail("no ISO9660 primary volume descriptor at sector 16");
    }
    std::unique_ptr<DiscImage> img(new DiscImage(std::move(source)));
    img->volume_id_ = trim(reinterpret_cast<const char *>(&pvd[40]), 32);
    const std::uint32_t root_lba = u32le(&pvd[156 + 2]);
    const std::uint32_t root_size = u32le(&pvd[156 + 10]);
    std::string err;
    if (!img->scan(root_lba, root_size, "", 0, &err)) return fail(err.c_str());
    return img;
}

bool DiscImage::scan(std::uint32_t lba, std::uint32_t size, const std::string &prefix, int depth, std::string *error) {
    if (depth > 32) {
        *error = "directory nesting too deep";
        return false;
    }
    if (size > (64u << 20)) {
        *error = "directory record implausibly large";
        return false;
    }
    std::vector<std::uint8_t> d(size);
    if (source_->read(static_cast<std::uint64_t>(lba) * kSectorSize, d.data(), size) != size) {
        *error = "short read in directory";
        return false;
    }
    std::size_t pos = 0;
    while (pos < d.size()) {
        const std::size_t rec = d[pos];
        if (rec == 0) {
            pos = (pos / kSectorSize + 1) * kSectorSize;
            continue;
        }
        if (rec < 34 || pos + rec > d.size()) break;
        const std::uint32_t e_lba = u32le(&d[pos + 2]);
        const std::uint32_t e_size = u32le(&d[pos + 10]);
        const bool is_dir = (d[pos + 25] & 2) != 0;
        const std::size_t name_len = d[pos + 32];
        if (pos + 33 + name_len > d.size()) break;
        std::string name(reinterpret_cast<const char *>(&d[pos + 33]), name_len);
        const bool dot = name_len == 1 && (static_cast<std::uint8_t>(name[0]) == 0 || static_cast<std::uint8_t>(name[0]) == 1);
        pos += rec;
        if (dot) continue;
        const auto semi = name.find(';');
        if (semi != std::string::npos) name.resize(semi);
        const std::string full = prefix.empty() ? name : prefix + "/" + name;
        if (entries_.size() > 300000) {
            *error = "too many directory entries";
            return false;
        }
        entries_[upper(full)] = DiscFile{full, e_lba, e_size, is_dir};
        if (is_dir && !scan(e_lba, e_size, full, depth + 1, error)) return false;
    }
    return true;
}

std::optional<DiscFile> DiscImage::find(const std::string &path) const {
    std::string p = path;
    if (const auto colon = p.find(':'); colon != std::string::npos) p = p.substr(colon + 1);
    while (!p.empty() && p.front() == '/') p.erase(p.begin());
    auto it = entries_.find(upper(p));
    if (it == entries_.end()) return std::nullopt;
    return it->second;
}

std::size_t DiscImage::read_file(const DiscFile &file, std::uint64_t offset, void *dst, std::size_t len) const {
    if (file.directory || offset >= file.size) return 0;
    len = static_cast<std::size_t>(std::min<std::uint64_t>(len, file.size - offset));
    return source_->read(static_cast<std::uint64_t>(file.lba) * kSectorSize + offset, dst, len);
}

std::uint32_t DiscImage::read_sectors(std::uint64_t first_sector, std::uint32_t count, void *dst) const {
    std::uint32_t done = 0;
    auto *out = static_cast<std::uint8_t *>(dst);
    while (done < count) {
        const std::size_t got = source_->read((first_sector + done) * kSectorSize, out + static_cast<std::size_t>(done) * kSectorSize, kSectorSize);
        if (got != kSectorSize) break;
        ++done;
    }
    return done;
}

} // namespace type0
