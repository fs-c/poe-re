#include "game/event_log.hpp"

#include "game/log.hpp"

#define WIN32_LEAN_AND_MEAN
#include <share.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <system_error>
#include <utility>

namespace poe {
namespace {

using Clock = std::chrono::steady_clock;

// How often the writer wakes to write what is queued, and flushes.
constexpr auto kWriteEvery = std::chrono::milliseconds(250);
constexpr auto kFlushEvery = std::chrono::seconds(1);
// stop() gives up on its last line rather than wait longer for the queue
// (a thread killed at process exit may hold it).
constexpr auto kStopWait = std::chrono::milliseconds(200);

// The log the debug log lines go to.
std::atomic<EventLog*> g_sink_log{nullptr};

void put_number(std::string& out, double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", std::isfinite(v) ? v : 0.0);
    std::string_view s(buf);
    // Trailing zeros say nothing.
    while (s.back() == '0') {
        s.remove_suffix(1);
    }
    if (s.back() == '.') {
        s.remove_suffix(1);
    }
    out += s;
}

std::string local_time(const char* fmt) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[32];
    std::snprintf(buf, sizeof(buf), fmt, st.wYear, st.wMonth, st.wDay, st.wHour,
                  st.wMinute, st.wSecond);
    return buf;
}

// Others may read it meanwhile (tools/events.py tail).
std::FILE* open_for_write(const std::filesystem::path& path) {
    return _wfsopen(path.c_str(), L"wb", _SH_DENYWR);
}

}  // namespace

void json_string(std::string& out, std::string_view s) {
    out += '"';
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (u < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", u);
            out += buf;
        } else {
            out += c;
        }
    }
    out += '"';
}

void Event::key(std::string_view k) {
    line_ += line_.empty() ? "{" : ",";
    json_string(line_, k);
    line_ += ':';
}

Event& Event::add(std::string_view k, std::string_view v) {
    key(k);
    json_string(line_, v);
    return *this;
}

Event& Event::add(std::string_view k, std::int64_t v) {
    key(k);
    line_ += std::to_string(v);
    return *this;
}

Event& Event::add(std::string_view k, double v) {
    key(k);
    put_number(line_, v);
    return *this;
}

Event& Event::add(std::string_view k, bool v) {
    key(k);
    line_ += v ? "true" : "false";
    return *this;
}

Event& Event::add(std::string_view k, GridPoint v) {
    key(k);
    line_ += '[';
    line_ += std::to_string(v.x);
    line_ += ',';
    line_ += std::to_string(v.y);
    line_ += ']';
    return *this;
}

Event& Event::add(std::string_view k, const std::vector<std::string>& v) {
    key(k);
    line_ += '[';
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i > 0) {
            line_ += ',';
        }
        json_string(line_, v[i]);
    }
    line_ += ']';
    return *this;
}

Event& Event::raw(std::string_view k, std::string_view json) {
    key(k);
    line_ += json;
    return *this;
}

std::string Event::finish() && {
    line_ += line_.empty() ? "{}" : "}";
    return std::move(line_);
}

std::vector<std::string> files_over_cap(std::vector<LogFile> files, std::uint64_t cap,
                                        std::string_view keep) {
    std::uint64_t total = 0;
    for (const auto& f : files) {
        total += f.size;
    }
    std::sort(files.begin(), files.end(),
              [](const LogFile& a, const LogFile& b) { return a.written < b.written; });
    std::vector<std::string> out;
    for (const auto& f : files) {
        if (total <= cap) {
            break;
        }
        if (f.name == keep) {
            continue;
        }
        total -= f.size;
        out.push_back(f.name);
    }
    return out;
}

EventLog::~EventLog() {
    stop();
}

bool EventLog::start(std::filesystem::path dir) {
    if (thread_.joinable() || dir.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    dir_ = std::move(dir);
    stem_ = local_time("%04u%02u%02u-%02u%02u%02u");
    start_ = Clock::now();
    segment_ = 0;
    stopping_.store(false);
    thread_ = std::thread([this] { run(); });
    g_sink_log.store(this, std::memory_order_release);
    g_dbg_sink.store(&EventLog::sink, std::memory_order_release);
    return true;
}

void EventLog::stop() {
    if (!thread_.joinable()) {
        return;
    }
    g_dbg_sink.store(nullptr, std::memory_order_release);
    g_sink_log.store(nullptr, std::memory_order_release);
    if (on()) {
        auto e = event("session");
        e.add("what", "stop");
        std::string line = std::move(e).finish();
        if (mu_.try_lock_for(kStopWait)) {
            queue_.push_back({std::move(line), {}, false});
            mu_.unlock();
        }
    }
    stopping_.store(true);
    cv_.notify_all();
    thread_.join();
}

void EventLog::configure(bool on, std::uint64_t cap_bytes) {
    cap_.store(cap_bytes, std::memory_order_relaxed);
    if (on_.exchange(on) || !on) {
        return;
    }
    auto e = event("session");
    e.add("what", "start");
    e.add("when", local_time("%04u-%02u-%02u %02u:%02u:%02u"));
    e.add("build", __DATE__ " " __TIME__);
    write(std::move(e));
}

Event EventLog::event(std::string_view ev) const {
    std::string head = "{\"t\":";
    put_number(head, std::chrono::duration<double>(Clock::now() - start_).count());
    head += ",\"area\":";
    head += std::to_string(area());
    head += ",\"ev\":";
    json_string(head, ev);
    return Event(std::move(head));
}

void EventLog::write(Event&& e) {
    if (!on()) {
        return;
    }
    put({std::move(e).finish(), {}, false});
}

void EventLog::write_file(std::string name, std::vector<std::uint8_t> bytes) {
    if (!on()) {
        return;
    }
    put({std::move(name), std::move(bytes), true});
}

void EventLog::put(Item&& item) {
    std::lock_guard<std::timed_mutex> lock(mu_);
    if (stopping_.load() || queue_.size() >= kMaxQueued) {
        ++dropped_;
        return;
    }
    queue_.push_back(std::move(item));
}

std::string EventLog::path() const {
    std::lock_guard<std::mutex> lock(path_mu_);
    return path_;
}

void EventLog::sink(const char* text) {
    if (EventLog* log = g_sink_log.load(std::memory_order_acquire); log && log->on()) {
        auto e = log->event("log");
        e.add("text", text);
        log->write(std::move(e));
    }
}

void EventLog::open_segment() {
    char name[64];
    std::snprintf(name, sizeof(name), "%s-%03d.jsonl", stem_.c_str(), segment_++);
    const auto path = dir_ / name;
    file_ = open_for_write(path);
    written_ = 0;
    if (file_ == nullptr) {
        return;
    }
    std::setvbuf(file_, nullptr, _IOFBF, 1 << 16);
    {
        std::lock_guard<std::mutex> lock(path_mu_);
        path_ = path.string();
    }
    enforce_cap();
}

void EventLog::close_segment() {
    if (file_ == nullptr) {
        return;
    }
    std::fclose(file_);
    file_ = nullptr;
    {
        std::lock_guard<std::mutex> lock(path_mu_);
        path_.clear();
    }
    enforce_cap();
}

void EventLog::enforce_cap() {
    std::vector<LogFile> files;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir_, ec)) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        files.push_back({entry.path().filename().string(), entry.file_size(ec),
                         entry.last_write_time(ec).time_since_epoch().count()});
    }
    const std::string keep =
        file_ != nullptr ? std::filesystem::path(path()).filename().string() : "";
    for (const auto& name : files_over_cap(std::move(files), cap_.load(), keep)) {
        std::filesystem::remove(dir_ / name, ec);
    }
}

void EventLog::put_line(const std::string& line) {
    if (file_ == nullptr) {
        open_segment();
        if (file_ == nullptr) {
            return;
        }
    }
    std::fwrite(line.data(), 1, line.size(), file_);
    std::fputc('\n', file_);
    written_ += line.size() + 1;
    if (written_ >= kSegmentBytes) {
        close_segment();
    }
}

void EventLog::run() {
    std::vector<Item> batch;
    auto flushed = Clock::now();
    for (;;) {
        std::uint64_t dropped = 0;
        {
            std::unique_lock<std::timed_mutex> lock(mu_);
            cv_.wait_for(lock, kWriteEvery, [this] { return stopping_.load(); });
            batch.swap(queue_);
            dropped = std::exchange(dropped_, 0);
        }
        for (auto& item : batch) {
            if (!item.file) {
                put_line(item.line);
                continue;
            }
            std::error_code ec;
            const auto path = dir_ / item.line;
            if (std::filesystem::exists(path, ec)) {
                std::filesystem::last_write_time(
                    path, std::filesystem::file_time_type::clock::now(), ec);
            } else if (std::FILE* f = open_for_write(path)) {
                std::fwrite(item.bytes.data(), 1, item.bytes.size(), f);
                std::fclose(f);
            }
        }
        batch.clear();
        if (dropped > 0 && on()) {
            auto e = event("dropped");
            e.add("lines", static_cast<std::int64_t>(dropped));
            put_line(std::move(e).finish());
        }
        if (!on()) {
            close_segment();
        }
        if (file_ != nullptr && Clock::now() - flushed >= kFlushEvery) {
            std::fflush(file_);
            flushed = Clock::now();
        }
        if (stopping_.load()) {
            std::lock_guard<std::timed_mutex> lock(mu_);
            if (queue_.empty()) {
                break;
            }
        }
    }
    close_segment();
}

std::filesystem::path default_event_dir() {
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH]{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&default_event_dir), &mod)) {
        return {};
    }
    const DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path(std::wstring(path, n)).parent_path() / L"events";
}

}  // namespace poe
