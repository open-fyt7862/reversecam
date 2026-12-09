// Minimal self-contained test harness (no gtest needed on the host). Each TEST registers itself; main() runs all
// of them (or those whose name contains argv[1]) and returns non-zero on any failure.
#pragma once

#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace t {

struct Case {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> r;
    return r;
}
inline int& failures() {
    static int f = 0;
    return f;
}
inline int& checks() {
    static int c = 0;
    return c;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

inline void fail(const char* file, int line, const std::string& what) {
    ++failures();
    std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, what.c_str());
}

template <typename A>
std::string show(const A& a) {
    std::ostringstream o;
    o << a;
    return o.str();
}

}  // namespace t

#define T_CAT2(a, b) a##b
#define T_CAT(a, b) T_CAT2(a, b)
#define TEST(name)                                        \
    static void name();                                   \
    static ::t::Registrar T_CAT(reg_, name)(#name, name); \
    static void name()

#define CHECK(cond)                                        \
    do {                                                   \
        ++::t::checks();                                   \
        if (!(cond)) ::t::fail(__FILE__, __LINE__, #cond); \
    } while (0)

#define CHECK_EQ(a, b)                                                                                   \
    do {                                                                                                 \
        ++::t::checks();                                                                                 \
        const auto t_a_ = (a);                                                                           \
        const auto t_b_ = (b);                                                                           \
        if (!(t_a_ == t_b_))                                                                             \
            ::t::fail(__FILE__, __LINE__,                                                                \
                      std::string(#a " == " #b " (") + ::t::show(t_a_) + " vs " + ::t::show(t_b_) + ")"); \
    } while (0)
