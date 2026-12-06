#include "game/json_line.hpp"

#include <charconv>
#include <cstdlib>

namespace poe {
namespace {

void skip_space(std::string_view s, std::size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
        ++i;
    }
}

void put_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

bool hex4(std::string_view s, std::size_t i, unsigned& out) {
    if (i + 4 > s.size()) {
        return false;
    }
    const auto r = std::from_chars(s.data() + i, s.data() + i + 4, out, 16);
    return r.ec == std::errc{} && r.ptr == s.data() + i + 4;
}

// A string at s[i] == '"': its text, i past the closing quote.
bool read_string(std::string_view s, std::size_t& i, std::string* out) {
    ++i;
    while (i < s.size()) {
        const char c = s[i++];
        if (c == '"') {
            return true;
        }
        if (c != '\\') {
            if (out != nullptr) {
                *out += c;
            }
            continue;
        }
        if (i >= s.size()) {
            return false;
        }
        const char e = s[i++];
        char plain = 0;
        switch (e) {
            case '"':
            case '\\':
            case '/':
                plain = e;
                break;
            case 'b':
                plain = '\b';
                break;
            case 'f':
                plain = '\f';
                break;
            case 'n':
                plain = '\n';
                break;
            case 'r':
                plain = '\r';
                break;
            case 't':
                plain = '\t';
                break;
            case 'u': {
                unsigned cp = 0;
                if (!hex4(s, i, cp)) {
                    return false;
                }
                i += 4;
                unsigned lo = 0;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' &&
                    s[i + 1] == 'u' && hex4(s, i + 2, lo) && lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    i += 6;
                }
                if (out != nullptr) {
                    put_utf8(*out, cp);
                }
                continue;
            }
            default:
                return false;
        }
        if (out != nullptr) {
            *out += plain;
        }
    }
    return false;
}

// Moves i past the value at s[i].
bool skip_value(std::string_view s, std::size_t& i, int depth = 0) {
    skip_space(s, i);
    if (i >= s.size() || depth > 32) {
        return false;
    }
    const char c = s[i];
    if (c == '"') {
        return read_string(s, i, nullptr);
    }
    if (c == '{' || c == '[') {
        const char close = c == '{' ? '}' : ']';
        ++i;
        skip_space(s, i);
        if (i < s.size() && s[i] == close) {
            ++i;
            return true;
        }
        for (;;) {
            if (c == '{') {
                skip_space(s, i);
                if (i >= s.size() || s[i] != '"' || !read_string(s, i, nullptr)) {
                    return false;
                }
                skip_space(s, i);
                if (i >= s.size() || s[i++] != ':') {
                    return false;
                }
            }
            if (!skip_value(s, i, depth + 1)) {
                return false;
            }
            skip_space(s, i);
            if (i >= s.size()) {
                return false;
            }
            if (s[i] == ',') {
                ++i;
                continue;
            }
            if (s[i] == close) {
                ++i;
                return true;
            }
            return false;
        }
    }
    // A number, true, false or null.
    const std::size_t from = i;
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && s[i] != ' ') {
        ++i;
    }
    return i > from;
}

std::optional<double> number_of(std::string_view text) {
    double v = 0.0;
    const auto r = std::from_chars(text.data(), text.data() + text.size(), v);
    if (r.ec != std::errc{} || r.ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return v;
}

// The elements' texts of a JSON list.
std::optional<std::vector<std::string_view>> elements(std::string_view s) {
    std::size_t i = 0;
    skip_space(s, i);
    if (i >= s.size() || s[i] != '[') {
        return std::nullopt;
    }
    std::vector<std::string_view> out;
    ++i;
    skip_space(s, i);
    if (i < s.size() && s[i] == ']') {
        return out;
    }
    for (;;) {
        skip_space(s, i);
        const std::size_t from = i;
        if (!skip_value(s, i)) {
            return std::nullopt;
        }
        out.push_back(s.substr(from, i - from));
        skip_space(s, i);
        if (i >= s.size()) {
            return std::nullopt;
        }
        if (s[i] == ']') {
            return out;
        }
        if (s[i++] != ',') {
            return std::nullopt;
        }
    }
}

std::optional<GridPoint> point_of(std::string_view text) {
    const auto xs = elements(text);
    if (!xs || xs->size() != 2) {
        return std::nullopt;
    }
    const auto x = number_of((*xs)[0]);
    const auto y = number_of((*xs)[1]);
    if (!x || !y) {
        return std::nullopt;
    }
    return GridPoint{static_cast<int>(*x), static_cast<int>(*y)};
}

}  // namespace

std::optional<JsonLine> JsonLine::parse(std::string_view s) {
    JsonLine out;
    std::size_t i = 0;
    skip_space(s, i);
    if (i >= s.size() || s[i++] != '{') {
        return std::nullopt;
    }
    skip_space(s, i);
    if (i < s.size() && s[i] == '}') {
        return out;
    }
    for (;;) {
        skip_space(s, i);
        std::string key;
        if (i >= s.size() || s[i] != '"' || !read_string(s, i, &key)) {
            return std::nullopt;
        }
        skip_space(s, i);
        if (i >= s.size() || s[i++] != ':') {
            return std::nullopt;
        }
        skip_space(s, i);
        const std::size_t from = i;
        if (!skip_value(s, i)) {
            return std::nullopt;
        }
        out.fields_.emplace_back(std::move(key), std::string(s.substr(from, i - from)));
        skip_space(s, i);
        if (i >= s.size()) {
            return std::nullopt;
        }
        if (s[i] == '}') {
            return out;
        }
        if (s[i++] != ',') {
            return std::nullopt;
        }
    }
}

const std::string* JsonLine::raw(std::string_view key) const {
    for (const auto& [k, v] : fields_) {
        if (k == key) {
            return &v;
        }
    }
    return nullptr;
}

std::optional<std::string> JsonLine::str(std::string_view key) const {
    const auto* v = raw(key);
    if (v == nullptr || v->empty() || (*v)[0] != '"') {
        return std::nullopt;
    }
    std::string out;
    std::size_t i = 0;
    if (!read_string(*v, i, &out)) {
        return std::nullopt;
    }
    return out;
}

std::optional<double> JsonLine::num(std::string_view key) const {
    const auto* v = raw(key);
    return v != nullptr ? number_of(*v) : std::nullopt;
}

std::optional<std::int64_t> JsonLine::integer(std::string_view key) const {
    const auto* v = raw(key);
    if (v == nullptr) {
        return std::nullopt;
    }
    std::int64_t out = 0;
    const auto r = std::from_chars(v->data(), v->data() + v->size(), out);
    if (r.ec != std::errc{} || r.ptr != v->data() + v->size()) {
        return std::nullopt;
    }
    return out;
}

std::optional<bool> JsonLine::boolean(std::string_view key) const {
    const auto* v = raw(key);
    if (v == nullptr) {
        return std::nullopt;
    }
    if (*v == "true") {
        return true;
    }
    if (*v == "false") {
        return false;
    }
    return std::nullopt;
}

std::optional<GridPoint> JsonLine::point(std::string_view key) const {
    const auto* v = raw(key);
    return v != nullptr ? point_of(*v) : std::nullopt;
}

std::optional<std::vector<GridPoint>> JsonLine::points(std::string_view key) const {
    const auto* v = raw(key);
    const auto xs = v != nullptr ? elements(*v) : std::nullopt;
    if (!xs) {
        return std::nullopt;
    }
    std::vector<GridPoint> out;
    for (const auto x : *xs) {
        const auto p = point_of(x);
        if (!p) {
            return std::nullopt;
        }
        out.push_back(*p);
    }
    return out;
}

std::optional<std::vector<std::string>> JsonLine::strings(std::string_view key) const {
    const auto* v = raw(key);
    const auto xs = v != nullptr ? elements(*v) : std::nullopt;
    if (!xs) {
        return std::nullopt;
    }
    std::vector<std::string> out;
    for (const auto x : *xs) {
        std::string s;
        std::size_t i = 0;
        if (x.empty() || x[0] != '"' || !read_string(x, i, &s)) {
            return std::nullopt;
        }
        out.push_back(std::move(s));
    }
    return out;
}

std::optional<std::vector<double>> JsonLine::numbers(std::string_view key) const {
    const auto* v = raw(key);
    const auto xs = v != nullptr ? elements(*v) : std::nullopt;
    if (!xs) {
        return std::nullopt;
    }
    std::vector<double> out;
    out.reserve(xs->size());
    for (const auto x : *xs) {
        const auto n = number_of(x);
        if (!n) {
            return std::nullopt;
        }
        out.push_back(*n);
    }
    return out;
}

std::optional<std::vector<std::int64_t>> JsonLine::integers(std::string_view key) const {
    const auto* v = raw(key);
    const auto xs = v != nullptr ? elements(*v) : std::nullopt;
    if (!xs) {
        return std::nullopt;
    }
    std::vector<std::int64_t> out;
    out.reserve(xs->size());
    for (const auto x : *xs) {
        std::int64_t n = 0;
        const auto r = std::from_chars(x.data(), x.data() + x.size(), n);
        if (r.ec != std::errc{} || r.ptr != x.data() + x.size()) {
            return std::nullopt;
        }
        out.push_back(n);
    }
    return out;
}

std::optional<JsonLine> JsonLine::object(std::string_view key) const {
    const auto* v = raw(key);
    return v != nullptr ? parse(*v) : std::nullopt;
}

std::optional<std::vector<JsonLine>> JsonLine::objects(std::string_view key) const {
    const auto* v = raw(key);
    const auto xs = v != nullptr ? elements(*v) : std::nullopt;
    if (!xs) {
        return std::nullopt;
    }
    std::vector<JsonLine> out;
    out.reserve(xs->size());
    for (const auto x : *xs) {
        auto o = parse(x);
        if (!o) {
            return std::nullopt;
        }
        out.push_back(std::move(*o));
    }
    return out;
}

}  // namespace poe
