#pragma once

#include "model/grid.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace poe {

// One event: a JSON object on one line. Starts with the header EventLog::event
// writes ({"t":..,"area":..,"ev":".."), then add() appends fields in order.
class Event {
   public:
    Event() = default;
    explicit Event(std::string head) : line_(std::move(head)) {}

    Event& add(std::string_view key, std::string_view v);
    Event& add(std::string_view key, const char* v) { return add(key, std::string_view(v)); }
    Event& add(std::string_view key, const std::string& v) { return add(key, std::string_view(v)); }
    Event& add(std::string_view key, std::int64_t v);
    Event& add(std::string_view key, std::int32_t v) { return add(key, std::int64_t{v}); }
    Event& add(std::string_view key, std::uint32_t v) { return add(key, std::int64_t{v}); }
    Event& add(std::string_view key, std::uint64_t v);
    // An address would be a bool: hex() it.
    Event& add(std::string_view key, const void* v) = delete;
    Event& add(std::string_view key, double v);
    Event& add(std::string_view key, float v) { return add(key, static_cast<double>(v)); }
    Event& add(std::string_view key, bool v);
    Event& add(std::string_view key, GridPoint v);
    Event& add(std::string_view key, const std::vector<GridPoint>& v);
    Event& add(std::string_view key, const std::vector<std::string>& v);
    // `v` as a string, "0x" and hex digits: an address, a status code.
    Event& hex(std::string_view key, std::uint64_t v);
    // `json` (an object, a list of them) is written as it is.
    Event& raw(std::string_view key, std::string_view json);
    // Fields already written out ("key":value,...), appended as they are.
    Event& splice(std::string_view fields);

    // The line, closed, without the newline.
    [[nodiscard]] std::string finish() &&;

   private:
    void key(std::string_view k);
    std::string line_;
};

// A JSON string literal of `s`, quotes included.
void json_string(std::string& out, std::string_view s);

// Where events go: the event log (EventLog), or a test's tape.
class EventSink {
   public:
    // Any thread. An event of kind `ev` with the header filled in.
    [[nodiscard]] virtual Event event(std::string_view ev) const = 0;
    virtual void write(Event&& e) = 0;
    // Any thread. A side file <name>, written unless one of that name exists.
    // The bytes are copied only when it is new.
    virtual void write_file(const std::string& name, std::span<const std::uint8_t> bytes) = 0;
    // The area number in every event from now on.
    virtual void set_area(int n) = 0;
    [[nodiscard]] virtual int area() const = 0;

   protected:
    ~EventSink() = default;
};

// Where every event goes: the sink an EventScope set (the overlay's event log
// while it runs, a test's tape while a run plays), else one that drops them.
// Any thread.
[[nodiscard]] EventSink& events();

// Sets the sink events() returns while it lives. One at a time: a second
// while one is set is a bug, and aborts.
class EventScope {
   public:
    explicit EventScope(EventSink& sink);
    ~EventScope();
    EventScope(const EventScope&) = delete;
    EventScope& operator=(const EventScope&) = delete;
};

// Events written before the event log runs (the overlay's preparing, while
// the last overlay still writes the session), kept to be written to it later
// with the time of then. At most kMax; those beyond are counted (a "dropped"
// event).
class HeldEvents final : public EventSink {
   public:
    static constexpr std::size_t kMax = 1000;

    [[nodiscard]] Event event(std::string_view ev) const override;
    void write(Event&& e) override;
    // Side files are not kept: none is written before the log runs.
    void write_file(const std::string& name, std::span<const std::uint8_t> bytes) override;
    void set_area(int) override {}
    [[nodiscard]] int area() const override { return 0; }

    // Writes them to `to`, in order, and forgets them.
    void release(EventSink& to);

   private:
    std::mutex mu_;
    std::vector<std::string> lines_;
    std::uint64_t dropped_ = 0;
};

// A file in the log's directory, for the size cap.
struct LogFile {
    std::string name;
    std::uint64_t size = 0;
    std::int64_t written = 0;  // last write, any monotonic unit
};

// The files to delete, oldest written first, so that the rest fit in `cap`
// bytes. Those in `keep` (the file being written, the session's first) are
// never among them.
[[nodiscard]] std::vector<std::string> files_over_cap(std::vector<LogFile> files,
                                                      std::uint64_t cap,
                                                      const std::vector<std::string>& keep);

// The game process the log is written in: a session is one process.
struct LogProcess {
    std::uint32_t pid = 0;
    std::int64_t created_ms = 0;  // Unix time
    // This process (the overlay's: event_log_win.cpp).
    [[nodiscard]] static LogProcess current();
};

// Everything the overlay observes, as JSON lines in <dir>/<start>-<n>.jsonl
// (`t` in seconds since the session began, `area` the area's number in the
// session, `ev` the kind; see AGENTS.md and tools/events.py). A file is closed
// at kSegmentBytes and a new one begun; when one is closed the oldest files in
// the directory are deleted until it fits the cap. Side files (write_file)
// count too.
//
// A session is one game process. The first overlay loaded into it begins the
// session ("session" start, with kFormat); one loaded later (a reload)
// continues it: the same <start>, the next <n>, `t` and `area` going on, a
// "reload" line, and the lines of the area it is in since its "area" line for
// the Sim to resume from (take_resume).
//
// Lines are queued from any thread and written by the log's own thread, which
// flushes about once a second. Events reach it through events() while an
// EventScope sets it.
class EventLog final : public EventSink {
   public:
    static constexpr std::uint64_t kSegmentBytes = 64ull << 20;
    // Lines queued before the writer drops them (counted in a "dropped" event).
    static constexpr std::size_t kMaxQueued = 200000;

    EventLog() = default;
    ~EventLog();
    EventLog(const EventLog&) = delete;
    EventLog& operator=(const EventLog&) = delete;

    // The format of the lines, in each "session" start line. Raised only for a
    // change old lines cannot be read through (AGENTS.md: fields and kinds
    // are only ever added).
    static constexpr int kFormat = 1;

    // Starts the writer, beginning the session or continuing the one
    // `process` began. False when it already runs.
    bool start(std::filesystem::path dir, LogProcess process);
    // Writes a "session" stop line, flushes and stops the writer. Idempotent.
    void stop();
    // Any thread.
    void configure(std::uint64_t cap_bytes);
    // Started and not stopped: lines are written.
    [[nodiscard]] bool on() const { return on_.load(std::memory_order_relaxed); }

    // Continuing a session: the lines of the area the last overlay was in,
    // its "area" line first. Empty after the first call, and when the session
    // is new or had no area.
    [[nodiscard]] std::vector<std::string> take_resume();

    // The area number in every line from now on.
    void set_area(int n) override { area_.store(n, std::memory_order_relaxed); }
    [[nodiscard]] int area() const override { return area_.load(std::memory_order_relaxed); }

    // Any thread. An event of kind `ev` with the header filled in.
    [[nodiscard]] Event event(std::string_view ev) const override;
    void write(Event&& e) override;
    // Any thread. <dir>/<name>, written unless a file of that name exists
    // (then only its write time is renewed, so the cap keeps it).
    void write_file(const std::string& name, std::span<const std::uint8_t> bytes) override;

    // The file being written, empty when none.
    [[nodiscard]] std::string path() const;
    [[nodiscard]] std::filesystem::path dir() const { return dir_; }

   private:
    struct Item {
        std::string line;  // a line, or a side file's name
        std::vector<std::uint8_t> bytes;
        bool file = false;
    };

    void run();
    void open_segment();
    void close_segment();
    void enforce_cap();
    void put(Item&& item);
    void put_line(const std::string& line);

    // Begins the session or continues it; the first line.
    void open_session(const LogProcess& process);

    std::filesystem::path dir_;
    std::string stem_;
    std::vector<std::string> resume_;
    std::chrono::steady_clock::time_point start_{};
    std::atomic<bool> on_{false};
    std::atomic<std::uint64_t> cap_{1ull << 30};
    std::atomic<int> area_{0};

    std::timed_mutex mu_;
    std::condition_variable_any cv_;
    std::vector<Item> queue_;
    // Side files queued since start: one of them again only renews its time.
    std::unordered_set<std::string> side_files_;
    std::uint64_t dropped_ = 0;
    std::atomic<bool> stopping_{false};
    std::thread thread_;

    // Writer thread only.
    std::FILE* file_ = nullptr;
    std::uint64_t written_ = 0;
    int segment_ = 0;
    std::string path_;
    mutable std::mutex path_mu_;
};

// <directory of this DLL>/events, empty when it cannot be found (the
// overlay's: event_log_win.cpp).
[[nodiscard]] std::filesystem::path default_event_dir();

// The newest lines of the kinds `evs` in a log directory, every session's,
// oldest first: at most `max`, read from the newest files until `max` are
// found or `max_bytes` are read.
[[nodiscard]] std::vector<std::string> recent_events(const std::filesystem::path& dir,
                                                     const std::vector<std::string>& evs,
                                                     std::size_t max,
                                                     std::uint64_t max_bytes);

}  // namespace poe
