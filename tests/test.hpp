#pragma once

#include <cstdio>
#include <string>

inline int g_test_fails = 0;

inline void check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        ++g_test_fails;
    }
}

void test_explore_plan();
void test_auto_play();
void test_automation();
void test_beliefs();
void test_decide();
void test_event_log();
void test_frame_log();
void test_reload();
