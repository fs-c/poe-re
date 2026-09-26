#pragma once

#include "game/pattern.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace poe {

struct MemoryRegion {
    std::uintptr_t start = 0;
    std::size_t size = 0;
};

// The Path of Exile module we are loaded into, plus SEH-safe reads of its
// memory. Not a handle to an external process.
class Game {
   public:
    Game() = default;

    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;

    bool init();

    [[nodiscard]] bool ready() const { return image_base_ != 0; }
    [[nodiscard]] std::uintptr_t image_base() const { return image_base_; }
    [[nodiscard]] std::size_t image_size() const { return image_size_; }

    [[nodiscard]] std::uintptr_t rva_to_va(std::uint64_t rva) const {
        return image_base_ + static_cast<std::uintptr_t>(rva);
    }

    bool read(std::uintptr_t address, void* dst, std::size_t bytes) const;
    bool write(std::uintptr_t address, const void* src, std::size_t bytes) const;

    template <typename T>
    std::optional<T> read(std::uintptr_t address) const {
        T value{};
        if (!read(address, &value, sizeof(T))) {
            return std::nullopt;
        }
        return value;
    }

    template <typename T>
    bool write(std::uintptr_t address, const T& value) const {
        return write(address, &value, sizeof(T));
    }

    std::optional<std::string> read_ascii(std::uintptr_t address,
                                          std::size_t max_len) const;
    std::optional<std::wstring> read_utf16(std::uintptr_t address,
                                           std::size_t max_chars) const;

    [[nodiscard]] bool pointer_in_image(std::uintptr_t p) const;
    [[nodiscard]] const std::vector<MemoryRegion>& executable_image_regions()
        const {
        return exec_regions_;
    }
    [[nodiscard]] std::vector<std::uintptr_t> find_pattern(
        const BytePattern& pattern,
        const std::vector<MemoryRegion>& regions,
        std::size_t alignment = 1,
        const char* tag = nullptr) const;

    // `insn` is the start of an instruction whose signed 32-bit displacement
    // is at `disp_off`. Target = insn + insn_len + disp.
    [[nodiscard]] std::optional<std::uintptr_t> resolve_rip_rel32(
        std::uintptr_t insn,
        std::size_t disp_off,
        std::size_t insn_len) const;

   private:
    void collect_exec_regions();

    std::uintptr_t image_base_ = 0;
    std::size_t image_size_ = 0;
    std::vector<MemoryRegion> exec_regions_;
};

}  // namespace poe
