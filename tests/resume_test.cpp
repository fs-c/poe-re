#include "base/event_log.hpp"
#include "base/json_line.hpp"
#include "sim/auto_play.hpp"
#include "sim/observer.hpp"
#include "sim/resume.hpp"
#include "test.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace poe;
using namespace poe::sim;

namespace {

using Clock = std::chrono::steady_clock;

// A log as build v1 wrote it: what a reload of a later build must still fold.
// When a kind's "v" is raised, this is replaced in the same change.
const std::vector<std::string> kResumeV1 = {
    R"({"t":10,"area":3,"ev":"area","address":"0x1f2e3d4c","player":[100,100]})",
    R"({"t":10.5,"area":3,"ev":"walk","file":"walk-0123456789abcdef.bin","width":800,"height":600,"bytes_per_row":400,"min_walk":1})",
    R"({"t":11,"area":3,"ev":"autoplay","running":true,"mode":"route","note":""})",
    R"({"t":12,"area":3,"ev":"player","pos":[150,120]})",
    R"({"t":13,"area":3,"ev":"action","skill":"0x2a0f","using":true,"pos":[160,125]})",
    R"({"t":14,"area":3,"ev":"memo","v":1,"kind":"activate","id":812,"place":[200,130],"failures":1,"cut_short":0,"engaged":false,"invested":2.5,"stalls":0})",
    R"({"t":15,"area":3,"ev":"memo","v":1,"kind":"activate","id":812,"place":[200,130],"failures":3,"cut_short":0,"engaged":false,"gave_up":"clicks did not take","invested":4,"stalls":0})",
    R"({"t":15.5,"area":3,"ev":"memo","v":1,"kind":"loot","id":900,"place":[210,140],"failures":0,"cut_short":0,"engaged":false,"stalls":1,"stalled_for":3.5})",
    R"({"t":16,"area":3,"ev":"skipped","v":1,"cells":[[336,48],[368,48]]})",
    R"({"t":17,"area":3,"ev":"log","text":"a line with \"ev\":\"area\", in it"})",
    R"({"t":18,"area":3,"ev":"autoplay","running":true,"to":[400,300],"mode":"route","note":""})",
    R"({"t":19,"area":3,"ev":"player","pos":[170,130]})",
    R"({"t":19.1,"area":3,"ev":"player","pos":)",  // cut short by a crash
};

void test_json_line() {
    const auto l = JsonLine::parse(
        R"({"t":1.25,"area":2,"ev":"x","s":"a\"b\\c\u000aé","n":-3,"b":true,)"
        R"("p":[4,-5],"ps":[[1,2],[3,4]],"list":["Life","Pos"],"nested":{"a":[1,{"b":2}]},"z":null})");
    check(l.has_value(), "json: parses");
    if (!l) {
        return;
    }
    check(l->t() == 1.25 && l->area() == 2 && l->ev() == "x", "json: header");
    check(l->str("s") == std::string("a\"b\\c\n\xc3\xa9"), "json: escapes");
    check(l->integer("n") == -3 && l->num("n") == -3.0, "json: numbers");
    check(l->boolean("b") == true, "json: bool");
    check(l->point("p") == GridPoint{4, -5}, "json: point");
    check(l->points("ps") == std::vector<GridPoint>{{1, 2}, {3, 4}}, "json: points");
    check(l->strings("list") == std::vector<std::string>{"Life", "Pos"}, "json: strings");
    check(l->has("nested") && !l->str("nested") && l->has("z"), "json: nested kept, skipped");
    check(!l->str("missing") && !l->integer("s") && !l->point("n"), "json: wrong type is empty");
    check(!JsonLine::parse(R"({"t":1,"a":)") && !JsonLine::parse("[1]") &&
              !JsonLine::parse(R"({"a":"open)"),
          "json: broken lines");
}

void test_fold_v1() {
    const auto r = fold_resume(kResumeV1);
    check(r.has_value(), "fold: v1 folds");
    if (!r) {
        return;
    }
    check(r->address == 0x1f2e3d4c && r->area == 3, "fold: the area");
    check(r->walk_w == 800 && r->walk_h == 600, "fold: the walk grid");
    check(r->running && r->destination == GridPoint{400, 300}, "fold: auto-play, going somewhere");
    check(r->seen == std::vector<GridPoint>{{100, 100}, {150, 120}, {160, 125}, {170, 130}},
          "fold: where the player was");
    check(r->skipped == std::vector<GridPoint>{{336, 48}, {368, 48}}, "fold: cells given up");
    check(r->memos.size() == 2, "fold: a memo per entity");
    if (r->memos.size() == 2) {
        // The log ends at t 19: each memo's time counts on from its line.
        const auto& a = r->memos[0];
        check(a.key.kind == TaskKind::Activate && a.key.id == 812 &&
                  a.key.place == GridPoint{200, 130} && a.failures == 3 &&
                  a.gave_up == "clicks did not take" && a.invested_s == 8.0f,
              "fold: the last memo line wins, its time invested counted to the log's end");
        const auto& b = r->memos[1];
        check(b.key.kind == TaskKind::Loot && b.stalls == 1 && b.stalled_s == 0.0f &&
                  b.invested_s < 0.0f,
              "fold: a memo never acted on, its ban run out by the log's end");
        const auto now = Clock::now();
        const Memo m = memo_from(a, now);
        check(m.gave_up == kGaveUpClicks, "fold: the reason is the build's own");
        check(std::abs(m.invested_s(now) - 8.0f) < 0.01f, "fold: time invested");
        check(memo_from(b, now).first == Clock::time_point{} &&
                  memo_from(b, now).stalled_until == Clock::time_point{},
              "fold: a ban run out is not put back");
    }
    // Ending at t 16, the ban logged at 15.5 for 3.5 s has 3 s left.
    const auto early = fold_resume({kResumeV1.begin(), kResumeV1.begin() + 9});
    check(early && early->memos.size() == 2 && early->memos[1].stalled_s == 3.0f &&
              memo_from(early->memos[1], Clock::now()).stalled_until > Clock::now(),
          "fold: still left alone for what is left of the ban");
    check(r->dropped.empty(), "fold: nothing dropped");
}

void test_fold_rules() {
    check(!fold_resume({}) && !fold_resume({R"({"t":1,"area":1,"ev":"player","pos":[1,1]})"}),
          "fold: nothing without an area line");
    auto lines = kResumeV1;
    lines.push_back(R"({"t":20,"area":3,"ev":"autoplay","running":false,"mode":"off","note":""})");
    auto r = fold_resume(lines);
    check(r && !r->running && !r->destination && r->memos.empty(),
          "fold: auto-play stopped forgets the memos");
    lines = kResumeV1;
    lines.push_back(R"({"t":20,"area":3,"ev":"memo","v":2,"kind":"loot","id":1,"place":[0,0]})");
    lines.push_back(R"({"t":21,"area":3,"ev":"skipped","cells":[[1,1]]})");
    r = fold_resume(lines);
    check(r && r->memos.empty() && r->skipped.empty() && r->dropped.size() == 2,
          "fold: a kind of another version is dropped whole");
    check(r && r->running && r->seen.size() == 4, "fold: the rest is folded");
    lines = kResumeV1;
    lines.push_back(
        R"({"t":20,"area":3,"ev":"autoplay","running":true,"to":[160,125],"learning":true,"mode":"learn","note":""})");
    r = fold_resume(lines);
    check(r && r->running && r->learning && r->destination == GridPoint{160, 125},
          "fold: the learning mode");
    AutoPlay play(Planning::NextTick);
    play.resume(r->destination, r->learning, {});
    check(play.on() && play.learning(), "fold: auto-play goes on learning");
    lines = kResumeV1;
    lines.push_back(
        R"({"t":20,"area":3,"ev":"item","what":"appear","id":51,"name":"Chaos Orb","rarity":"Normal","path":"Metadata/Items/Currency/CurrencyRerollRare","pos":[300,200]})");
    lines.push_back(
        R"({"t":20,"area":3,"ev":"item","what":"appear","id":52,"name":"Scroll","rarity":"Normal","path":"","pos":[310,200]})");
    lines.push_back(R"({"t":21,"area":3,"ev":"item","what":"gone","id":52,"name":"Scroll","rarity":"Normal","pos":[310,200]})");
    lines.push_back(
        R"({"t":21,"area":3,"ev":"poi","what":"appear","id":60,"kind":"waypoint","icon":"Waypoint","pos":[500,400],"hidden":false,"targetable":true,"opened":false,"encounter":false,"progress":0})");
    r = fold_resume(lines);
    check(r && r->items.size() == 1 && r->items[0].id == 51 && r->items[0].name == "Chaos Orb" &&
              r->pois.size() == 1 && r->pois[0].kind == MapPoiKind::Waypoint &&
              r->pois[0].at == GridPoint{500, 400},
          "fold: the ground items still there, the POIs");
}

std::vector<std::string> read_lines(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() != ".jsonl") {
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            out.push_back(line);
        }
    }
    return out;
}

std::vector<std::string> of_kind(const std::vector<std::string>& lines, const char* ev) {
    std::vector<std::string> out;
    for (const auto& l : lines) {
        if (l.find(std::string(R"("ev":")") + ev + "\"") != std::string::npos) {
            out.push_back(l);
        }
    }
    return out;
}

// Memos logged, folded back and put in another memory, are the same memos;
// adopted, they are not logged again.
void test_memo_round_trip() {
    const auto dir = std::filesystem::temp_directory_path() / "poe-re-memo-round-trip";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto now = Clock::now();
    EntityMemory memory;
    Memo& chest = memory[TaskKey{TaskKind::Activate, 812, {200, 130}}];
    chest.failures = 3;
    chest.gave_up = kGaveUpClicks;
    chest.first = now - std::chrono::seconds(4);
    Memo& item = memory[TaskKey{TaskKind::Loot, 900, {210, 140}}];
    item.stalls = 1;
    item.stalled_until = now + std::chrono::seconds(2);
    memory[TaskKey{TaskKind::Kill, 77, {}}];  // looked up only: not logged
    {
        EventLog log;
        log.start(dir, LogProcess{7, 7});
        const EventScope scope(log);
        MemoLog memos;
        memos.tick(memory, now);
        memos.tick(memory, now);  // unchanged: nothing more
        log.stop();
    }
    auto lines = of_kind(read_lines(dir), "memo");
    check(lines.size() == 2, "memo log: one line per memo that has something");
    lines.insert(lines.begin(), R"({"t":0,"area":1,"ev":"area","address":"0x1"})");
    const auto r = fold_resume(lines);
    EntityMemory back;
    if (r) {
        for (const auto& m : r->memos) {
            back[m.key] = memo_from(m, now);
        }
    }
    const auto same = [&](const TaskKey& k) {
        const Memo* a = memory.find(k);
        const Memo* b = back.find(k);
        return a != nullptr && b != nullptr && a->failures == b->failures &&
               a->cut_short == b->cut_short && a->engaged == b->engaged &&
               a->gave_up == b->gave_up && a->stalls == b->stalls &&
               std::abs(a->invested_s(now) - b->invested_s(now)) < 0.01f &&
               (a->stalled_until > now) == (b->stalled_until > now);
    };
    check(same({TaskKind::Activate, 812, {200, 130}}) && same({TaskKind::Loot, 900, {210, 140}}),
          "memo log: folded back the same");
    std::filesystem::remove_all(dir, ec);
    {
        EventLog log;
        log.start(dir, LogProcess{7, 8});
        const EventScope scope(log);
        MemoLog memos;
        memos.adopt(back);
        memos.tick(back, now);
        log.stop();
    }
    check(of_kind(read_lines(dir), "memo").empty(), "memo log: adopted ones are not logged again");
    std::filesystem::remove_all(dir, ec);
}

FrameSnapshot observed_frame() {
    FrameSnapshot snap;
    snap.activity.valid = true;
    snap.activity.pos = {120, 80};
    GroundItem item;
    item.id = 31;
    item.at = {125, 82};
    item.name = "Chaos Orb";
    item.rarity = kRarityNormal;
    item.path = "Metadata/Items/Currency/CurrencyRerollRare";
    snap.activity.ground_items.push_back(item);
    MapPoi chest;
    chest.id = 40;
    chest.at = {130, 90};
    chest.kind = MapPoiKind::Chest;
    chest.opened = true;
    chest.progress = 2;
    snap.activity.pois.push_back(chest);
    Door door;
    door.id = 50;
    door.at = {140, 95};
    door.closed = true;
    snap.activity.doors.push_back(door);
    auto walk = std::make_shared<WalkMap>();
    walk->width = 64;
    walk->height = 64;
    walk->bytes_per_row = 32;
    walk->packed.assign(32 * 64, 0x11);
    snap.activity.walk = walk;
    snap.explore.running = true;
    snap.explore.destination = GridPoint{300, 200};
    snap.pilot.mode = PilotMode::Route;
    return snap;
}

// What the Observer logged, folded back into another Observer: seeing the same
// frame, it logs nothing.
void test_observer_round_trip() {
    const auto dir = std::filesystem::temp_directory_path() / "poe-re-observer-round-trip";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto snap = observed_frame();
    const auto now = Clock::now();
    {
        EventLog log;
        log.start(dir, LogProcess{9, 9});
        const EventScope scope(log);
        log.set_area(4);
        auto a = log.event("area");
        a.add("address", "0x4").add("player", snap.activity.pos);
        log.write(std::move(a));
        Observer first;
        first.tick(snap, now);
        log.stop();
    }
    auto lines = read_lines(dir);
    const auto area = std::find_if(lines.begin(), lines.end(), [](const std::string& l) {
        return l.find(R"("ev":"area")") != std::string::npos;
    });
    lines.erase(lines.begin(), area);
    check(of_kind(lines, "autoplay").size() == 1 &&
              of_kind(lines, "autoplay")[0].find(R"("to":[300,200])") != std::string::npos,
          "observer: auto-play's destination is logged");
    std::filesystem::remove_all(dir, ec);
    {
        EventLog log;
        log.start(dir, LogProcess{9, 10});
        const EventScope scope(log);
        log.set_area(4);
        Observer second;
        second.resume(lines);
        second.tick(snap, now + std::chrono::seconds(1));
        log.stop();
    }
    const auto again = read_lines(dir);
    const bool quiet = std::all_of(again.begin(), again.end(), [](const std::string& l) {
        return l.find(R"("ev":"session")") != std::string::npos;
    });
    check(quiet, "observer: resumed, the same frame logs nothing");
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

void test_reload() {
    test_json_line();
    test_fold_v1();
    test_fold_rules();
    test_memo_round_trip();
    test_observer_round_trip();
}
