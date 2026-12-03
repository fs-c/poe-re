#include "test.hpp"

#include <cstdio>

// The pure parts of the Sim (planning, automation, config), without the game.
int main() {
    test_automation();
    test_decide();
    test_event_log();
    test_explore_plan();
    test_reload();
    if (g_test_fails != 0) {
        std::printf("%d failed\n", g_test_fails);
        return 1;
    }
    std::printf("sim ok\n");
    return 0;
}
