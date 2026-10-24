#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace poe {

// IDA-style array-of-bytes. "48 8B 0D ?? ?? ?? ??" — `??` / `?` are wildcards.
class BytePattern {
public:
    static std::optional<BytePattern> parse(std::string_view text);

    [[nodiscard]] std::size_t size() const { return bytes_.size(); }
    [[nodiscard]] std::vector<std::size_t> find_all(std::span<const std::uint8_t> haystack) const;

private:
    [[nodiscard]] bool matches_at(std::span<const std::uint8_t> haystack, std::size_t pos) const;
    void recompute_probe();

    std::vector<std::uint8_t> bytes_;
    std::vector<std::uint8_t> mask_; // 0xFF = compare, 0x00 = wildcard
    std::size_t probe_off_ = 0;
    bool has_probe_ = false;
};

} // namespace poe
