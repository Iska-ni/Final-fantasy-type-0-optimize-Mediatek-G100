#pragma once
// Read-only ISO9660 view of a PSP UMD image, with 64-bit offsets throughout.
//
// The data source is abstract so the same code can read a plain file (tests, Termux) and, later, an
// Android content-resolver file descriptor. Nothing is cached or copied: reads go straight to the source.
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace type0 {

constexpr std::uint32_t kSectorSize = 2048;

class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual std::uint64_t size() const = 0;
    // Reads up to len bytes at offset; returns the number of bytes read (0 at or past the end).
    virtual std::size_t read(std::uint64_t offset, void *dst, std::size_t len) const = 0;
};

class FileSource final : public ByteSource {
public:
    explicit FileSource(const std::string &path);
    ~FileSource() override;
    bool ok() const { return file_ != nullptr; }
    std::uint64_t size() const override { return size_; }
    std::size_t read(std::uint64_t offset, void *dst, std::size_t len) const override;

private:
    std::FILE *file_{};
    std::uint64_t size_{};
};

struct DiscFile {
    std::string path;       // as stored, without the device prefix
    std::uint32_t lba{};    // first sector of the file's extent
    std::uint64_t size{};
    bool directory{};
};

class DiscImage {
public:
    // Returns nullptr and fills error when the source is not a plain ISO9660 image.
    static std::unique_ptr<DiscImage> open(std::shared_ptr<ByteSource> source, std::string *error);

    // Accepts "disc0:/PSP_GAME/...", "/PSP_GAME/..." or "PSP_GAME/..."; case-insensitive.
    std::optional<DiscFile> find(const std::string &path) const;

    // Byte read inside a file's extent. Returns bytes read (clamped to the file size).
    std::size_t read_file(const DiscFile &file, std::uint64_t offset, void *dst, std::size_t len) const;

    // Raw sector read (what the game does through the "umd1:" device). Returns sectors fully read.
    std::uint32_t read_sectors(std::uint64_t first_sector, std::uint32_t count, void *dst) const;

    const std::string &volume_id() const { return volume_id_; }
    std::uint64_t image_size() const { return source_->size(); }
    std::size_t entry_count() const { return entries_.size(); }

private:
    explicit DiscImage(std::shared_ptr<ByteSource> s) : source_(std::move(s)) {}
    bool scan(std::uint32_t lba, std::uint32_t size, const std::string &prefix, int depth, std::string *error);

    std::shared_ptr<ByteSource> source_;
    std::string volume_id_;
    std::map<std::string, DiscFile> entries_; // upper-case path -> file
};

} // namespace type0
