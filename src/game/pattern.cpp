#include "game/pattern.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>

namespace poe {
namespace {

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

// Higher = more common in x64 .text. memchr on 0x48 (REX.W) is a worst case.
int byte_commonness(std::uint8_t b) {
    if (b == 0x00 || b == 0xFF) {
        return 8;
    }
    if (b == 0x48 || b == 0x49 || b == 0x4C || b == 0x4D) {
        return 7;
    }
    if ((b & 0xF0) == 0x40) {
        return 6;
    }
    if (b == 0x89 || b == 0x8B || b == 0x8D || b == 0x83 || b == 0x81) {
        return 5;
    }
    if (b == 0x90 || b == 0xCC || b == 0xE8 || b == 0xE9 || b == 0x24) {
        return 4;
    }
    return 0;
}

}  // namespace

void BytePattern::recompute_probe() {
    probe_off_ = 0;
    has_probe_ = false;
    int best = 9;
    for (std::size_t i = 0; i < mask_.size(); ++i) {
        if (mask_[i] != 0xFF) {
            continue;
        }
        const int score = byte_commonness(bytes_[i]);
        if (!has_probe_ || score < best) {
            has_probe_ = true;
            best = score;
            probe_off_ = i;
        }
    }
}

std::optional<BytePattern> BytePattern::parse(std::string_view text) {
    BytePattern out;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() &&
               std::isspace(static_cast<unsigned char>(text[i]))) {
            ++i;
        }
        if (i >= text.size()) {
            break;
        }
        if (text[i] == '?') {
            ++i;
            if (i < text.size() && text[i] == '?') {
                ++i;
            }
            out.bytes_.push_back(0);
            out.mask_.push_back(0);
            continue;
        }
        if (i + 1 >= text.size()) {
            return std::nullopt;
        }
        const int hi = hex_nibble(text[i]);
        const int lo = hex_nibble(text[i + 1]);
        if (hi < 0 || lo < 0) {
            return std::nullopt;
        }
        i += 2;
        out.bytes_.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
        out.mask_.push_back(0xFF);
    }
    if (out.bytes_.empty()) {
        return std::nullopt;
    }
    out.recompute_probe();
    return out;
}

BytePattern BytePattern::from_bytes(std::vector<std::uint8_t> bytes,
                                    std::vector<std::uint8_t> mask) {
    BytePattern out;
    out.bytes_ = std::move(bytes);
    out.mask_ = std::move(mask);
    if (out.mask_.size() != out.bytes_.size()) {
        out.mask_.assign(out.bytes_.size(), 0xFF);
    }
    out.recompute_probe();
    return out;
}

std::string BytePattern::to_string() const {
    std::string s;
    s.reserve(bytes_.size() * 3);
    for (std::size_t i = 0; i < bytes_.size(); ++i) {
        if (i != 0) {
            s.push_back(' ');
        }
        if (mask_[i] == 0) {
            s += "??";
        } else {
            char buf[3];
            std::snprintf(buf, sizeof(buf), "%02X", bytes_[i]);
            s += buf;
        }
    }
    return s;
}

void BytePattern::put_u64(std::size_t offset, std::uint64_t value) {
    if (offset + 8 > bytes_.size()) {
        bytes_.resize(offset + 8, 0);
        mask_.resize(offset + 8, 0);
    }
    for (int i = 0; i < 8; ++i) {
        bytes_[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
        mask_[offset + i] = 0xFF;
    }
    recompute_probe();
}

bool BytePattern::matches_at(std::span<const std::uint8_t> haystack,
                             std::size_t pos) const {
    if (pos + bytes_.size() > haystack.size()) {
        return false;
    }
    for (std::size_t i = 0; i < bytes_.size(); ++i) {
        if (mask_[i] != 0 && haystack[pos + i] != bytes_[i]) {
            return false;
        }
    }
    return true;
}

std::vector<std::size_t> BytePattern::find_all(
    std::span<const std::uint8_t> haystack,
    std::size_t alignment) const {
    std::vector<std::size_t> hits;
    if (bytes_.empty() || haystack.size() < bytes_.size()) {
        return hits;
    }
    if (alignment == 0) {
        alignment = 1;
    }

    if (!has_probe_) {
        for (std::size_t pos = 0; pos + bytes_.size() <= haystack.size();
             pos += alignment) {
            hits.push_back(pos);
        }
        return hits;
    }

    const auto* start = haystack.data();
    const auto* last_found =
        start + haystack.size() - bytes_.size() + probe_off_;
    const auto probe = bytes_[probe_off_];
    const auto* search = start + probe_off_;

    while (search <= last_found) {
        const auto* found = static_cast<const std::uint8_t*>(
            std::memchr(search, probe,
                        static_cast<std::size_t>(last_found - search + 1)));
        if (found == nullptr) {
            break;
        }
        const auto pos = static_cast<std::size_t>(found - probe_off_ - start);
        if (pos % alignment == 0 && matches_at(haystack, pos)) {
            hits.push_back(pos);
        }
        search = found + 1;
    }
    return hits;
}

}  // namespace poe
