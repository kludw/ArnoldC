// a C++ host of an ArnoldC object, through its --emit-header header
#include "api.h"
#include <cstdio>
static int32_t plus_one(int32_t x) { return x + 1; }
// api_bail / api_die are [[noreturn]]: no -Wreturn-type after them
static int keep(int x) {
    if (x) return x;
    api_bail(1);
}
static int keep2(int x) {
    if (x) return x;
    api_die(2);
}
int main() {
    t_3api__3Rec r = {};
    r.f_tag = 2; r.f_ok = true; r.f_arr.a[2] = 3; r.f_name = "x"; r.f_cb = plus_one; r.f_t = 10; r.f_i = 1;
    t_3api__3Num n; n.f_i = 100;
    ar_str s = {reinterpret_cast<const uint8_t *>("abcd"), 4};
    int64_t v = api_sum(&r, n, t_3api__3Big_LOW, t_3api__4Wide_TOP, nullptr, &s);
    t_3api__6Packed p = api_pack(7);
    std::fflush(stdout);
    std::printf("C++ %lld %d %lld %zu %zu\n", (long long)v, api_count(5, 1, 2), (long long)p.f_b,
                sizeof(t_3api__6Packed), alignof(t_3api__3Rec));
    return v == 125 && keep(1) == 1 && keep2(3) == 3 ? 0 : 1;
}
