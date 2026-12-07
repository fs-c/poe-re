#pragma once

#include "model/grid.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace poe {

// One event log line read back: a JSON object whose fields are looked up by
// key. Values nested deeper than a list of numbers or strings are kept as
// their text (an object or a list of objects reads as JsonLines of its own).
// A field that is missing or of another type reads as empty.
class JsonLine {
   public:
    // Empty when `line` is not one JSON object.
    [[nodiscard]] static std::optional<JsonLine> parse(std::string_view line);

    [[nodiscard]] bool has(std::string_view key) const { return raw(key) != nullptr; }
    [[nodiscard]] std::optional<std::string> str(std::string_view key) const;
    [[nodiscard]] std::optional<double> num(std::string_view key) const;
    [[nodiscard]] std::optional<std::int64_t> integer(std::string_view key) const;
    [[nodiscard]] std::optional<bool> boolean(std::string_view key) const;
    // [x,y]
    [[nodiscard]] std::optional<GridPoint> point(std::string_view key) const;
    // [[x,y],...]
    [[nodiscard]] std::optional<std::vector<GridPoint>> points(std::string_view key) const;
    // ["a",...]
    [[nodiscard]] std::optional<std::vector<std::string>> strings(std::string_view key) const;
    // [1,2.5,...]
    [[nodiscard]] std::optional<std::vector<double>> numbers(std::string_view key) const;
    // [1,2,...]
    [[nodiscard]] std::optional<std::vector<std::int64_t>> integers(std::string_view key) const;
    // {...}
    [[nodiscard]] std::optional<JsonLine> object(std::string_view key) const;
    // [{...},...]
    [[nodiscard]] std::optional<std::vector<JsonLine>> objects(std::string_view key) const;
    // A value's JSON text as it stands (an object, a list of them); empty
    // when missing.
    [[nodiscard]] std::string text(std::string_view key) const {
        const auto* v = raw(key);
        return v != nullptr ? *v : std::string{};
    }

    // The header every event has.
    [[nodiscard]] double t() const { return num("t").value_or(0.0); }
    [[nodiscard]] int area() const { return static_cast<int>(integer("area").value_or(0)); }
    [[nodiscard]] std::string ev() const { return str("ev").value_or(""); }

   private:
    // A value's JSON text.
    [[nodiscard]] const std::string* raw(std::string_view key) const;

    std::vector<std::pair<std::string, std::string>> fields_;
};

}  // namespace poe
