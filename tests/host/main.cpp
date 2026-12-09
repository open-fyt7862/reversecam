#include <cstdio>
#include <cstring>

#include "TestMain.h"

int main(int argc, char** argv) {
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    int failedCases = 0;
    for (const t::Case& c : t::registry()) {
        if (filter && !std::strstr(c.name, filter)) continue;
        const int before = t::failures();
        c.fn();
        ++run;
        const bool ok = t::failures() == before;
        if (!ok) ++failedCases;
        std::printf("[%s] %s\n", ok ? " OK " : "FAIL", c.name);
    }
    std::printf("\n%d tests, %d checks, %d failed tests, %d failed checks\n", run, t::checks(), failedCases,
                t::failures());
    return failedCases == 0 && run > 0 ? 0 : 1;
}
