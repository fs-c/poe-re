#pragma once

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

// User-mode, 8-byte aligned. Heap objects and std containers pass this.
[[nodiscard]] inline bool plausible_ptr(std::uintptr_t p) {
    return p >= 0x10000 && (p >> 47) == 0 && (p & 7) == 0;
}

std::string utf8_from_wide(std::wstring_view wide);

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
    // .dat row string: UTF-16 when the second byte is 0, else printable
    // ASCII. Empty when unreadable.
    std::string read_dat_string(std::uintptr_t address,
                                std::size_t max_chars = 96) const;

    [[nodiscard]] bool pointer_in_image(std::uintptr_t p) const;
    // Every match of an IDA-style AOB in the image's executable sections.
    // `tag` names the pattern in the log.
    [[nodiscard]] std::vector<std::uintptr_t> find_code(std::string_view aob,
                                                        const char* tag) const;
    // The one match, or empty (logged) when there are none or several.
    [[nodiscard]] std::optional<std::uintptr_t> find_unique_code(
        std::string_view aob,
        const char* tag) const;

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
