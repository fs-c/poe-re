#include "sim/belief_check.hpp"
#include "sim/beliefs.hpp"
#include "sim/frame_log.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// Measures the beliefs (sim/beliefs.hpp) from the frames of a session played
// in the game: the event log's "frame" lines (sim/frame_log.hpp), with the
// census's "died" events.
//
//   belief-check [--dir DIR] [--session PREFIX | --all]
//   belief-check --list
//
// DIR is the event log's directory (default build/events: where
// `tools/deploy.sh pull` puts the guest's). The newest session is read, or
// the one whose start time begins with PREFIX, or every one. --list prints
// the registry: every belief, how we know, what goes by it.
//
// Exit 0 when no belief is contradicted, 1 when one is, 2 when there is
// nothing to read.

using namespace poe;
using namespace poe::sim;

namespace {

// <start>-<n>.jsonl: the session's start, empty for any other file.
std::string session_of(const std::filesystem::path& p) {
    const std::string name = p.filename().string();
    // 20261203-231851-000.jsonl
    if (name.size() != 25 || p.extension() != ".jsonl" || name[8] != '-' || name[15] != '-') {
        return {};
    }
    return name.substr(0, 15);
}

void list_beliefs() {
    for (const auto& b : beliefs()) {
        std::printf("%s%s\n    %s\n    known:   %s\n    used by: %s\n", b.id,
                    b.checked ? "" : "  (not measured from frames)", b.claim, b.source,
                    b.used_by);
    }
}

// One session's frames through the checker; whether any belief is
// contradicted. `frames`: how many there were.
bool check_session(const std::filesystem::path& dir, const std::string& session,
                   const std::vector<std::filesystem::path>& files, std::int64_t& frames) {
    BeliefChecker checker;
    const LogRead read = check_log(checker, dir, files);
    frames = checker.frames();
    std::printf("session %s: %lld frames, %.0f s of auto-play playing\n", session.c_str(),
                static_cast<long long>(checker.frames()), checker.played_s());
    if (read.unread > 0) {
        // Not read in part: said, so that a report on few frames is not
        // taken for one on all of them.
        std::printf("  %lld frames could not be read (%s)\n",
                    static_cast<long long>(read.unread), read.why.c_str());
    }
    const auto results = checker.results();
    std::fputs(format_results(results).c_str(), stdout);
    return std::any_of(results.begin(), results.end(), [](const BeliefResult& r) {
        return r.verdict == Verdict::Contradicted;
    });
}

}  // namespace

int main(int argc, char** argv) {
    std::filesystem::path dir = "build/events";
    std::string session;
    bool all = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--list") {
            list_beliefs();
            return 0;
        }
        if (arg == "--all") {
            all = true;
        } else if (arg == "--dir" && i + 1 < argc) {
            dir = argv[++i];
        } else if (arg == "--session" && i + 1 < argc) {
            session = argv[++i];
        } else {
            std::fprintf(stderr,
                         "usage: belief-check [--dir DIR] [--session PREFIX | --all]\n"
                         "       belief-check --list\n");
            return 2;
        }
    }
    std::map<std::string, std::vector<std::filesystem::path>> sessions;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (const auto s = session_of(entry.path()); !s.empty()) {
            sessions[s].push_back(entry.path());
        }
    }
    if (sessions.empty()) {
        std::fprintf(stderr, "belief-check: no event log in %s\n", dir.string().c_str());
        return 2;
    }
    if (!all) {
        // The one asked for, else the newest.
        auto pick = std::prev(sessions.end());
        if (!session.empty()) {
            pick = std::find_if(sessions.begin(), sessions.end(), [&](const auto& s) {
                return s.first.compare(0, session.size(), session) == 0;
            });
            if (pick == sessions.end()) {
                std::fprintf(stderr, "belief-check: no session %s in %s\n", session.c_str(),
                             dir.string().c_str());
                return 2;
            }
        }
        auto only = *pick;
        sessions.clear();
        sessions.insert(std::move(only));
    }
    bool contradicted = false;
    std::int64_t frames = 0;
    for (auto& [name, files] : sessions) {
        std::sort(files.begin(), files.end());
        std::int64_t n = 0;
        contradicted = check_session(dir, name, files, n) || contradicted;
        frames += n;
    }
    std::printf("\nnot measured from frames (belief-check --list):");
    for (const auto& b : beliefs()) {
        if (!b.checked) {
            std::printf(" %s", b.id);
        }
    }
    std::printf("\n");
    if (frames == 0) {
        std::fprintf(stderr, "belief-check: no frames: was auto-play on in that session, with a "
                             "build that writes them?\n");
        return 2;
    }
    return contradicted ? 1 : 0;
}
