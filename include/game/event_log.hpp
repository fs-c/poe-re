#pragma once

#include "game/grid.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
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
    Event& add(std::string_view key, double v);
    Event& add(std::string_view key, float v) { return add(key, static_cast<double>(v)); }
    Event& add(std::string_view key, bool v);
    Event& add(std::string_view key, GridPoint v);
    Event& add(std::string_view key, const std::vector<std::string>& v);
    // `json` is written as it is.
    Event& raw(std::string_view key, std::string_view json);

    // The line, closed, without the newline.
    [[nodiscard]] std::string finish() &&;

   private:
    void key(std::string_view k);
    std::string line_;
};

// A JSON string literal of `s`, quotes included.
void json_string(std::string& out, std::string_view s);

// A file in the log's directory, for the size cap.
struct LogFile {
    std::string name;
    std::uint64_t size = 0;
    std::int64_t written = 0;  // last write, any monotonic unit
};

// The files to delete, oldest written first, so that the rest fit in `cap`
// bytes. `keep` (the file being written) is never one of them.
[[nodiscard]] std::vector<std::string> files_over_cap(std::vector<LogFile> files,
                                                      std::uint64_t cap,
                                                      std::string_view keep);

// Everything the overlay observes, as JSON lines in <dir>/<start>-<n>.jsonl
// (`t` in seconds since start(), `area` the area's number since start, `ev` the
// kind; see AGENTS.md and tools/events.py). A file is closed at kSegmentBytes
// and a new one begun; when one is closed the oldest files in the directory are
// deleted until it fits the cap. Side files (write_file) count too.
//
// Lines are queued from any thread and written by the log's own thread, which
// flushes about once a second. While set, every debug log line is an event
// ("log").
class EventLog {
   public:
    static constexpr std::uint64_t kSegmentBytes = 64ull << 20;
    // Lines queued before the writer drops them (counted in a "dropped" event).
    static constexpr std::size_t kMaxQueued = 200000;

    EventLog() = default;
    ~EventLog();
    EventLog(const EventLog&) = delete;
    EventLog& operator=(const EventLog&) = delete;

    // Starts the writer; off until configure() turns it on. False when it
    // already runs.
    bool start(std::filesystem::path dir);
    // Writes a "session" stop line, flushes and stops the writer. Idempotent.
    void stop();
    // Any thread. Off: events are dropped and the file is closed.
    void configure(bool on, std::uint64_t cap_bytes);
    [[nodiscard]] bool on() const { return on_.load(std::memory_order_relaxed); }

    // The area number in every line from now on.
    void set_area(int n) { area_.store(n, std::memory_order_relaxed); }
    [[nodiscard]] int area() const { return area_.load(std::memory_order_relaxed); }

    // Any thread. An event of kind `ev` with the header filled in.
    [[nodiscard]] Event event(std::string_view ev) const;
    void write(Event&& e);
    // Any thread. <dir>/<name>, written unless a file of that name exists
    // (then only its write time is renewed, so the cap keeps it).
    void write_file(std::string name, std::vector<std::uint8_t> bytes);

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
    static void sink(const char* text);

    std::filesystem::path dir_;
    std::string stem_;
    std::chrono::steady_clock::time_point start_{};
    std::atomic<bool> on_{false};
    std::atomic<std::uint64_t> cap_{1ull << 30};
    std::atomic<int> area_{0};

    std::timed_mutex mu_;
    std::condition_variable_any cv_;
    std::vector<Item> queue_;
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

// <directory of this DLL>/events, empty when it cannot be found.
[[nodiscard]] std::filesystem::path default_event_dir();

}  // namespace poe
