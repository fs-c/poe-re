#include "base/event_log.hpp"

#include "build_id.hpp"
#include "base/json_line.hpp"

#ifdef _WIN32
#include <share.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iterator>
#include <optional>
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

// Drops every event: events() while no EventScope sets a sink.
class NoSink final : public EventSink {
   public:
    [[nodiscard]] Event event(std::string_view) const override { return Event(); }
    void write(Event&&) override {}
    void write_file(const std::string&, std::span<const std::uint8_t>) override {}
    void set_area(int) override {}
    [[nodiscard]] int area() const override { return 0; }
};

NoSink g_no_sink;
std::atomic<EventSink*> g_sink{nullptr};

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

// The local time, as strftime writes it.
std::string local_time(const char* fmt) {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), fmt, &tm);
    return buf;
}

// Others may read it meanwhile (tools/events.py tail).
std::FILE* open_for_write(const std::filesystem::path& path) {
#ifdef _WIN32
    return _wfsopen(path.c_str(), L"wb", _SH_DENYWR);
#else
    return std::fopen(path.c_str(), "wb");
#endif
}

std::int64_t unix_ms_now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string segment_name(const std::string& stem, int segment) {
    char name[64];
    std::snprintf(name, sizeof(name), "%s-%03d.jsonl", stem.c_str(), segment);
    return name;
}

// "<yyyymmdd-hhmmss>-<nnn>.jsonl": the stem and the segment number.
std::optional<std::pair<std::string, int>> parse_segment_name(const std::string& name) {
    if (name.size() != 25 || name[8] != '-' || name[15] != '-' || !name.ends_with(".jsonl")) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < 19; ++i) {
        if (i != 8 && i != 15 && (name[i] < '0' || name[i] > '9')) {
            return std::nullopt;
        }
    }
    return std::pair{name.substr(0, 15), std::stoi(name.substr(16, 3))};
}

std::vector<std::string> read_lines(const std::filesystem::path& path) {
    std::vector<std::string> out;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        out.push_back(std::move(line));
    }
    return out;
}

// The newest session in a directory, when `process` began it: its stem, the
// number of its next segment and its start (Unix ms).
struct OnDisk {
    std::string stem;
    int next = 0;
    std::int64_t start_ms = 0;
};

std::optional<OnDisk> session_of(const std::filesystem::path& dir, const LogProcess& process) {
    OnDisk s;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        const auto seg = parse_segment_name(entry.path().filename().string());
        if (!seg) {
            continue;
        }
        if (seg->first > s.stem) {
            s.stem = seg->first;
            s.next = 0;
        }
        if (seg->first == s.stem) {
            s.next = (std::max)(s.next, seg->second + 1);
        }
    }
    if (s.stem.empty()) {
        return std::nullopt;
    }
    std::ifstream in(dir / segment_name(s.stem, 0), std::ios::binary);
    std::string first;
    if (!std::getline(in, first)) {
        return std::nullopt;
    }
    const auto head = JsonLine::parse(first);
    if (!head || head->ev() != "session" || head->str("what") != "start" ||
        head->integer("pid") != static_cast<std::int64_t>(process.pid) ||
        head->integer("process") != process.created_ms) {
        return std::nullopt;
    }
    const auto start = head->integer("epoch_ms");
    if (!start) {
        return std::nullopt;
    }
    s.start_ms = *start;
    return s;
}

// The lines since the session's last "area" line, that one first; segments
// are read newest first until one has it. Empty when none has.
std::vector<std::string> area_lines(const std::filesystem::path& dir, const std::string& stem,
                                    int next) {
    std::vector<std::string> out;
    for (int seg = next - 1; seg >= 0; --seg) {
        auto lines = read_lines(dir / segment_name(stem, seg));
        // The header is written first and quotes in a string are escaped:
        // only an "area" event has this.
        const auto it = std::find_if(lines.rbegin(), lines.rend(), [](const std::string& l) {
            return l.find("\"ev\":\"area\",") != std::string::npos;
        });
        const auto from = it == lines.rend() ? lines.begin() : std::prev(it.base());
        out.insert(out.begin(), std::make_move_iterator(from),
                   std::make_move_iterator(lines.end()));
        if (it != lines.rend()) {
            return out;
        }
    }
    return {};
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

Event& Event::add(std::string_view k, std::uint64_t v) {
    key(k);
    line_ += std::to_string(v);
    return *this;
}

Event& Event::hex(std::string_view k, std::uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(v));
    return add(k, std::string_view(buf));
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

Event& Event::add(std::string_view k, const std::vector<GridPoint>& v) {
    key(k);
    line_ += '[';
    for (std::size_t i = 0; i < v.size(); ++i) {
        line_ += i > 0 ? ",[" : "[";
        line_ += std::to_string(v[i].x);
        line_ += ',';
        line_ += std::to_string(v[i].y);
        line_ += ']';
    }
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

Event& Event::splice(std::string_view fields) {
    if (!fields.empty()) {
        line_ += line_.empty() ? "{" : ",";
        line_ += fields;
    }
    return *this;
}

std::string Event::finish() && {
    line_ += line_.empty() ? "{}" : "}";
    return std::move(line_);
}

EventSink& events() {
    EventSink* sink = g_sink.load(std::memory_order_acquire);
    return sink != nullptr ? *sink : g_no_sink;
}

EventScope::EventScope(EventSink& sink) {
    EventSink* none = nullptr;
    if (!g_sink.compare_exchange_strong(none, &sink, std::memory_order_acq_rel)) {
        std::fputs("EventScope: another sink is set already\n", stderr);
        std::abort();
    }
}

EventScope::~EventScope() {
    g_sink.store(nullptr, std::memory_order_release);
}

Event HeldEvents::event(std::string_view ev) const {
    std::string head = "{\"ev\":";
    json_string(head, ev);
    return Event(std::move(head));
}

void HeldEvents::write(Event&& e) {
    std::lock_guard<std::mutex> lock(mu_);
    if (lines_.size() >= kMax) {
        ++dropped_;
        return;
    }
    lines_.push_back(std::move(e).finish());
}

void HeldEvents::write_file(const std::string& name, std::span<const std::uint8_t>) {
    std::fprintf(stderr, "HeldEvents: side file %s before the event log runs\n", name.c_str());
    std::abort();
}

void HeldEvents::release(EventSink& to) {
    std::vector<std::string> lines;
    std::uint64_t dropped = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        lines.swap(lines_);
        dropped = std::exchange(dropped_, 0);
    }
    // Each line is {"ev":"<kind>"[,<fields>]}, kinds plain names.
    constexpr std::string_view kHead = "{\"ev\":\"";
    for (const auto& line : lines) {
        const auto kind_end = line.find('"', kHead.size());
        const std::string_view kind(line.data() + kHead.size(), kind_end - kHead.size());
        auto e = to.event(kind);
        // Past the kind's closing quote and the comma, without the closing brace.
        const auto from = kind_end + 2;
        if (from < line.size()) {
            e.splice(std::string_view(line).substr(from, line.size() - 1 - from));
        }
        to.write(std::move(e));
    }
    if (dropped > 0) {
        auto e = to.event("dropped");
        e.add("held", dropped);
        to.write(std::move(e));
    }
}

std::vector<std::string> files_over_cap(std::vector<LogFile> files, std::uint64_t cap,
                                        const std::vector<std::string>& keep) {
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
        if (std::find(keep.begin(), keep.end(), f.name) != keep.end()) {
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

bool EventLog::start(std::filesystem::path dir, LogProcess process) {
    if (thread_.joinable() || dir.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    dir_ = std::move(dir);
    stopping_.store(false);
    open_session(process);
    thread_ = std::thread([this] { run(); });
    return true;
}

void EventLog::open_session(const LogProcess& process) {
    const auto now_ms = unix_ms_now();
    resume_.clear();
    area_.store(0);
    on_.store(true);
    if (const auto s = session_of(dir_, process)) {
        stem_ = s->stem;
        segment_ = s->next;
        start_ = Clock::now() - std::chrono::milliseconds(now_ms - s->start_ms);
        resume_ = area_lines(dir_, stem_, segment_);
        if (!resume_.empty()) {
            if (const auto head = JsonLine::parse(resume_.front())) {
                area_.store(head->area());
            }
        }
        auto e = event("reload");
        e.add("build", kBuildId).add("log", kFormat);
        e.add("resume_lines", static_cast<std::int64_t>(resume_.size()));
        write(std::move(e));
        return;
    }
    stem_ = local_time("%Y%m%d-%H%M%S");
    segment_ = 0;
    start_ = Clock::now();
    auto e = event("session");
    e.add("what", "start");
    e.add("when", local_time("%Y-%m-%d %H:%M:%S"));
    e.add("build", kBuildId).add("log", kFormat);
    e.add("pid", process.pid).add("process", process.created_ms).add("epoch_ms", now_ms);
    write(std::move(e));
}

std::vector<std::string> EventLog::take_resume() {
    return std::exchange(resume_, {});
}

void EventLog::stop() {
    if (!thread_.joinable()) {
        return;
    }
    auto e = event("session");
    e.add("what", "stop");
    std::string line = std::move(e).finish();
    if (mu_.try_lock_for(kStopWait)) {
        queue_.push_back({std::move(line), {}, false});
        mu_.unlock();
    }
    on_.store(false);
    stopping_.store(true);
    cv_.notify_all();
    thread_.join();
}

void EventLog::configure(std::uint64_t cap_bytes) {
    cap_.store(cap_bytes, std::memory_order_relaxed);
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

void EventLog::write_file(const std::string& name, std::span<const std::uint8_t> bytes) {
    if (!on()) {
        return;
    }
    bool fresh = false;
    {
        std::lock_guard<std::timed_mutex> lock(mu_);
        fresh = side_files_.insert(name).second;
    }
    // Written already: the writer renews its time (an empty item, as it finds
    // the file there).
    put({name, fresh ? std::vector<std::uint8_t>(bytes.begin(), bytes.end())
                     : std::vector<std::uint8_t>{},
         true});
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


void EventLog::open_segment() {
    const auto path = dir_ / segment_name(stem_, segment_++);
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
    // The session's first segment has its start, which a reload continues from.
    std::vector<std::string> keep{segment_name(stem_, 0)};
    if (file_ != nullptr) {
        keep.push_back(std::filesystem::path(path()).filename().string());
    }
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
            } else if (item.bytes.empty()) {
                // A renewal of one the cap has deleted since: gone.
            } else if (std::FILE* f = open_for_write(path)) {
                std::fwrite(item.bytes.data(), 1, item.bytes.size(), f);
                std::fclose(f);
            }
        }
        batch.clear();
        if (dropped > 0) {
            auto e = event("dropped");
            e.add("lines", static_cast<std::int64_t>(dropped));
            put_line(std::move(e).finish());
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

std::vector<std::string> recent_events(const std::filesystem::path& dir,
                                       const std::vector<std::string>& evs, std::size_t max,
                                       std::uint64_t max_bytes) {
    std::error_code ec;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".jsonl") {
            files.emplace_back(entry.last_write_time(ec), entry.path());
        }
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        return a.first > b.first || (a.first == b.first && a.second > b.second);
    });
    // The kind is in the header, which every line begins with.
    std::vector<std::string> keys;
    for (const auto& ev : evs) {
        keys.push_back("\"ev\":\"" + ev + "\",");
    }
    constexpr std::size_t kHeader = 80;
    std::vector<std::string> out;  // newest first
    std::uint64_t read = 0;
    for (const auto& [when, path] : files) {
        if (out.size() >= max || read >= max_bytes) {
            break;
        }
        std::ifstream in(path, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        read += text.size();
        std::vector<std::string> found;
        for (std::size_t at = 0; at < text.size();) {
            const auto end = (std::min)(text.find('\n', at), text.size());
            const std::string_view line(text.data() + at, end - at);
            const auto head = line.substr(0, kHeader);
            if (std::any_of(keys.begin(), keys.end(), [&](const std::string& k) {
                    return head.find(k) != std::string_view::npos;
                })) {
                found.emplace_back(line);
            }
            at = end + 1;
        }
        for (auto it = found.rbegin(); it != found.rend() && out.size() < max; ++it) {
            out.push_back(std::move(*it));
        }
    }
    std::reverse(out.begin(), out.end());
    return out;
}

}  // namespace poe
