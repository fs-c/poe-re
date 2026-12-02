#include "game/census.hpp"
#include "game/event_log.hpp"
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

void test_files_over_cap() {
    const std::vector<LogFile> files{
        {"b.jsonl", 40, 2}, {"a.jsonl", 40, 1}, {"c.jsonl", 40, 3}, {"walk.bin", 10, 0}};
    check(files_over_cap(files, 1000, "c.jsonl").empty(), "cap: all fit");
    check(files_over_cap(files, 80, "c.jsonl") ==
              std::vector<std::string>{"walk.bin", "a.jsonl"},
          "cap: oldest written go first until it fits");
    check(files_over_cap(files, 0, "a.jsonl") ==
              std::vector<std::string>{"walk.bin", "b.jsonl", "c.jsonl"},
          "cap: the file being written stays");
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
    check(log.start(dir), "log: starts");
    log.write(log.event("dropped while off"));
    log.configure(true, 1ull << 30);
    log.set_area(7);
    auto e = log.event("probe");
    e.add("n", std::int32_t{1});
    log.write(std::move(e));
    log.write_file("side.bin", {1, 2, 3});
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
        check(text.find("dropped while off") == std::string::npos, "log: off drops");
        check(text.find(R"("ev":"session","what":"start")") != std::string::npos,
              "log: session start");
        check(text.find(R"("area":7,"ev":"probe","n":1})") != std::string::npos,
              "log: the event, with its area");
        check(text.find(R"("ev":"session","what":"stop")") != std::string::npos,
              "log: session stop");
        check(std::count(text.begin(), text.end(), '\n') == 3, "log: one line each");
    }
    check(read_all(dir / "side.bin") == std::string("\x01\x02\x03", 3), "log: side file");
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
}

}  // namespace

void test_event_log() {
    test_event_json();
    test_files_over_cap();
    test_event_log_writes();
    test_census_book();
}
