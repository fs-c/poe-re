#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace poe {

// IDA-style array-of-bytes. "48 8B 0D ?? ?? ?? ??" — `??` / `?` are wildcards.
class BytePattern {
public:
    static std::optional<BytePattern> parse(std::string_view text);
    static BytePattern from_bytes(std::vector<std::uint8_t> bytes, std::vector<std::uint8_t> mask);

    [[nodiscard]] bool empty() const { return bytes_.empty(); }
    [[nodiscard]] std::size_t size() const { return bytes_.size(); }
    [[nodiscard]] const std::vector<std::uint8_t>& bytes() const { return bytes_; }
    [[nodiscard]] const std::vector<std::uint8_t>& mask() const { return mask_; }
    [[nodiscard]] std::string to_string() const;

    // Write an 8-byte little-endian value at `offset` and mark those bytes as fixed.
    void put_u64(std::size_t offset, std::uint64_t value);

    [[nodiscard]] bool matches_at(std::span<const std::uint8_t> haystack, std::size_t pos) const;
    [[nodiscard]] std::vector<std::size_t> find_all(std::span<const std::uint8_t> haystack,
                                                    std::size_t alignment = 1) const;

private:
    std::vector<std::uint8_t> bytes_;
    std::vector<std::uint8_t> mask_; // 0xFF = compare, 0x00 = wildcard
    std::size_t needle_off_ = 0;
    std::size_t needle_len_ = 0;

    void recompute_needle();
};

} // namespace poe
