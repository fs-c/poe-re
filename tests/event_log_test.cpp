#include "model/census.hpp"
#include "base/event_log.hpp"
#include "test.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace poe;

namespace {

void test_event_json() {
    Event e(R"({"t":1,"area":2,"ev":"x")");
    e.add("s", "a\"b\\c\n").add("i", std::int32_t{-3}).add("u", std::uint32_t{0xC0000001u});
    e.add("f", 1.5).add("whole", 2.0).add("b", true).add("p", GridPoint{4, -5});
    e.add("list", std::vector<std::string>{"Life", "Positioned"});
    const std::string line = std::move(e).finish();
    check(line == R"({"t":1,"area":2,"ev":"x","s":"a\"b\\c\u000a","i":-3,"u":3221225473,)"
                  R"("f":1.5,"whole":2,"b":true,"p":[4,-5],"list":["Life","Positioned"]})",
          "event: json line, got " + line);
    check(std::move(Event{}).finish() == "{}", "event: empty object");
}

// A sink that keeps the lines, its header with a fixed time.
struct Tape final : EventSink {
    std::vector<std::string> lines;
    [[nodiscard]] Event event(std::string_view ev) const override {
        std::string head = R"({"t":9,"area":3,"ev":)";
        json_string(head, ev);
        return Event(std::move(head));
    }
    void write(Event&& e) override { lines.push_back(std::move(e).finish()); }
    void write_file(const std::string&, std::span<const std::uint8_t>) override {}
    void set_area(int) override {}
    [[nodiscard]] int area() const override { return 3; }
};

void test_held_events() {
    HeldEvents held;
    {
        const EventScope scope(held);
        auto e = events().event("scan");
        e.add("what", "aob").add("hits", std::int32_t{2}).add("tag", "a \"quoted\" tag");
        events().write(std::move(e));
        events().write(events().event("bare"));
    }
    events().write(events().event("nowhere"));  // no sink set: dropped
    Tape tape;
    held.release(tape);
    check(tape.lines == std::vector<std::string>{
                            R"({"t":9,"area":3,"ev":"scan","what":"aob","hits":2,)"
                            R"("tag":"a \"quoted\" tag"})",
                            R"({"t":9,"area":3,"ev":"bare"})"},
          "held: written later with the sink's header, fields as they were");
    held.release(tape);
    check(tape.lines.size() == 2, "held: released once");

    for (std::size_t i = 0; i < HeldEvents::kMax + 5; ++i) {
        held.write(held.event("x"));
    }
    Tape capped;
    held.release(capped);
    check(capped.lines.size() == HeldEvents::kMax + 1 &&
              capped.lines.back() == R"({"t":9,"area":3,"ev":"dropped","held":5})",
          "held: at most kMax, the rest counted");
}

void test_files_over_cap() {
    const std::vector<LogFile> files{
        {"b.jsonl", 40, 2}, {"a.jsonl", 40, 1}, {"c.jsonl", 40, 3}, {"walk.bin", 10, 0}};
    check(files_over_cap(files, 1000, {"c.jsonl"}).empty(), "cap: all fit");
    check(files_over_cap(files, 80, {"c.jsonl"}) ==
              std::vector<std::string>{"walk.bin", "a.jsonl"},
          "cap: oldest written go first until it fits");
    check(files_over_cap(files, 0, {"a.jsonl"}) ==
              std::vector<std::string>{"walk.bin", "b.jsonl", "c.jsonl"},
          "cap: the file being written stays");
    check(files_over_cap(files, 0, {"c.jsonl", "a.jsonl"}) ==
              std::vector<std::string>{"walk.bin", "b.jsonl"},
          "cap: the session's first file stays too");
}

std::string read_all(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void test_event_log_writes() {
    const auto dir = std::filesystem::temp_directory_path() / "poe-re-event-log-test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    EventLog log;
    check(log.start(dir, LogProcess{1, 1000}), "log: starts");
    log.set_area(7);
    auto e = log.event("probe");
    e.add("n", std::int32_t{1});
    log.write(std::move(e));
    const std::vector<std::uint8_t> side{1, 2, 3};
    log.write_file("side.bin", side);
    log.stop();
    std::vector<std::filesystem::path> logs;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() == ".jsonl") {
            logs.push_back(entry.path());
        }
    }
    check(logs.size() == 1, "log: one file");
    if (logs.size() == 1) {
        const std::string text = read_all(logs[0]);
        check(text.find(R"("ev":"session","what":"start")") != std::string::npos,
              "log: session start");
        check(text.find(R"("pid":1,"process":1000,"epoch_ms":)") != std::string::npos,
              "log: the session's process");
        check(text.find(R"("area":7,"ev":"probe","n":1})") != std::string::npos,
              "log: the event, with its area");
        check(text.find(R"("ev":"session","what":"stop")") != std::string::npos,
              "log: session stop");
        check(std::count(text.begin(), text.end(), '\n') == 3, "log: one line each");
    }
    check(read_all(dir / "side.bin") == std::string("\x01\x02\x03", 3), "log: side file");
    std::filesystem::remove_all(dir, ec);
}

std::vector<std::filesystem::path> jsonl_files(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> out;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() == ".jsonl") {
            out.push_back(entry.path());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// A second overlay in the same process goes on with the session; one in
// another process begins its own.
void test_event_log_reload() {
    const auto dir = std::filesystem::temp_directory_path() / "poe-re-event-log-reload";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    {
        // An older session of another process.
        std::ofstream old(dir / "20000101-000000-000.jsonl", std::ios::binary);
        old << R"({"t":0,"area":0,"ev":"session","what":"start","pid":1,"process":5,"epoch_ms":1})"
            << "\n";
    }
    const LogProcess game{42, 123456};
    {
        EventLog log;
        log.start(dir, game);
        log.set_area(1);
        auto a = log.event("area");
        a.add("address", "0x10").add("player", GridPoint{1, 1});
        log.write(std::move(a));
        log.set_area(2);
        auto b = log.event("area");
        b.add("address", "0x20").add("player", GridPoint{5, 5});
        log.write(std::move(b));
        auto p = log.event("player");
        p.add("pos", GridPoint{6, 6});
        log.write(std::move(p));
        log.stop();
    }
    auto files = jsonl_files(dir);
    check(files.size() == 2, "reload: the old session and a new one");
    {
        EventLog log;
        log.start(dir, game);
        const auto lines = log.take_resume();
        check(lines.size() == 3 && lines.front().find(R"("ev":"area","address":"0x20")") !=
                                       std::string::npos,
              "reload: resumes from the last area's line on");
        check(log.take_resume().empty(), "reload: taken once");
        check(log.area() == 2, "reload: the area number goes on");
        log.write(log.event("after"));
        log.stop();
    }
    files = jsonl_files(dir);
    check(files.size() == 3 && files[2].filename().string().ends_with("-001.jsonl") &&
              files[2].filename().string().substr(0, 15) ==
                  files[1].filename().string().substr(0, 15),
          "reload: the session's next segment");
    if (files.size() == 3) {
        const std::string text = read_all(files[2]);
        check(text.find(R"("area":2,"ev":"reload")") != std::string::npos, "reload: a reload line");
        const auto first = read_all(files[1]);
        const auto t_of = [](const std::string& s, const char* ev) {
            const auto at = s.find(std::string(R"("ev":")") + ev);
            const auto t = s.rfind(R"({"t":)", at);
            return std::stod(s.substr(t + 5));
        };
        check(t_of(text, "after") >= t_of(first, "player"), "reload: t goes on");
    }
    {
        EventLog log;
        log.start(dir, LogProcess{43, 999999});
        check(log.take_resume().empty() && log.area() == 0, "reload: another process begins anew");
        log.stop();
    }
    std::filesystem::remove_all(dir, ec);
}

void test_census_book() {
    using C = CensusChange;
    CensusBook book;
    const auto has = [](const std::vector<CensusBook::Change>& v, C what, std::uint32_t id) {
        return std::any_of(v.begin(), v.end(), [&](const CensusBook::Change& c) {
            return c.what == what && c.id == id;
        });
    };
    std::vector<Sighting> awake{{1, 0x100}, {2, 0x200}};
    std::vector<Sighting> sleep{{3, 0x300}};
    auto c = book.pass(awake, &sleep);
    check(c.size() == 3 && has(c, C::Appear, 1) && has(c, C::Appear, 3),
          "census: everything appears");
    // 2 leaves the awake list on a pass without the sleep list: held.
    awake = {{1, 0x100}};
    c = book.pass(awake, nullptr);
    check(c.empty(), "census: no verdict without the sleep list");
    // The next full pass finds it asleep; 3 is gone.
    sleep = {{2, 0x200}};
    c = book.pass(awake, &sleep);
    check(c.size() == 2 && has(c, C::Sleep, 2) && has(c, C::Gone, 3),
          "census: asleep, and gone");
    // It wakes; 1's id names another entity now.
    awake = {{1, 0x999}, {2, 0x200}};
    c = book.pass(awake, nullptr);
    check(c.size() == 3 && has(c, C::Wake, 2) && has(c, C::Gone, 1) && has(c, C::Appear, 1),
          "census: wakes, and a reused id is a new entity");
    check(book.size() == 2, "census: two known");

    // Seeded from the log on a reload: seen again, adopted, not appearing.
    CensusBook seeded;
    seeded.seed(5, true);
    seeded.seed(6, false);
    seeded.seed(7, true);
    awake = {{5, 0x500}};
    sleep = {{6, 0x600}};
    c = seeded.pass(awake, &sleep);
    check(c.size() == 3 && has(c, C::Adopt, 5) && has(c, C::Adopt, 6) && has(c, C::Gone, 7),
          "census: seeded ones adopted, the one not there gone");
    c = seeded.pass(awake, &sleep);
    check(c.empty(), "census: adopted ones are known");
}

}  // namespace

void test_recent_events() {
    const auto dir = std::filesystem::temp_directory_path() / "poe-re-recent-events";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    {
        std::ofstream a(dir / "20000101-000000-000.jsonl", std::ios::binary);
        a << R"({"t":1,"area":1,"ev":"travel","v":1})" << "\n"
          << R"({"t":2,"area":1,"ev":"log","text":"\"ev\":\"travel\","})" << "\n"
          << R"({"t":3,"area":1,"ev":"blink","v":1})" << "\n";
    }
    std::filesystem::last_write_time(dir / "20000101-000000-000.jsonl",
                                     std::filesystem::file_time_type::clock::now() -
                                         std::chrono::hours(1),
                                     ec);
    {
        std::ofstream b(dir / "20000102-000000-000.jsonl", std::ios::binary);
        b << R"({"t":4,"area":1,"ev":"travel","v":1})" << "\n"
          << R"({"t":5,"area":1,"ev":"player","pos":[1,1]})";
    }
    const auto all = recent_events(dir, {"travel", "blink"}, 10, 1 << 20);
    check(all.size() == 3, "recent: the kinds asked for, not a log line quoting one");
    check(all.size() == 3 && all.front().find("\"t\":1,") != std::string::npos &&
              all.back().find("\"t\":4,") != std::string::npos,
          "recent: oldest first, across sessions");
    const auto last = recent_events(dir, {"travel", "blink"}, 2, 1 << 20);
    check(last.size() == 2 && last.front().find("\"t\":3,") != std::string::npos,
          "recent: at most `max`, the newest");
    std::filesystem::remove_all(dir, ec);
}

void test_event_log() {
    test_recent_events();
    test_event_json();
    test_held_events();
    test_files_over_cap();
    test_event_log_writes();
    test_event_log_reload();
    test_census_book();
}
