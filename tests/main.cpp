#include "test.hpp"

#include <cstdio>
#include <cstring>

// The pure parts of the Sim (planning, automation, auto-play), without the
// game. With arguments, only the suites named.
int main(int argc, char** argv) {
    struct Suite {
        const char* name;
        void (*run)();
    };
    const Suite suites[] = {
        {"auto_play", &test_auto_play},   {"automation", &test_automation},
        {"beliefs", &test_beliefs},
        {"decide", &test_decide},         {"event_log", &test_event_log},
        {"explore_plan", &test_explore_plan}, {"frame_log", &test_frame_log},
        {"reload", &test_reload},
    };
    for (int i = 1; i < argc; ++i) {
        bool known = false;
        for (const auto& s : suites) {
            known = known || std::strcmp(argv[i], s.name) == 0;
        }
        if (!known) {
            std::printf("no suite %s; there are:", argv[i]);
            for (const auto& s : suites) {
                std::printf(" %s", s.name);
            }
            std::printf("\n");
            return 2;
        }
    }
    for (const auto& s : suites) {
        bool wanted = argc < 2;
        for (int i = 1; i < argc; ++i) {
            wanted = wanted || std::strcmp(argv[i], s.name) == 0;
        }
        if (wanted) {
            s.run();
        }
    }
    if (g_test_fails != 0) {
        std::printf("%d failed\n", g_test_fails);
        return 1;
    }
    std::printf("sim ok\n");
    return 0;
}
