/* C host of export_header.arnoldc: uses only the generated header. The
 * header spells ArnoldC's own type names (t_<module>__<Name>, the same
 * names as the object); a host may give them short names. */
#include <stdint.h>
#include <stdio.h>

#include "arnold.h"

typedef t_14export__header__6Target Target;
typedef t_14export__header__4Vec2 Vec2;
typedef t_14export__header__6Handle Handle;

int main(void) {
    Target t = {"T-1000", 9, true};
    Target r = arnold_rate(t, t_14export__header__4Mood_ANGRY);
    Vec2 v = arnold_scale((Vec2){1.5, -2.0}, 2.0);
    int64_t xs[3] = {1, 2, 3};
    printf("score %d\n", arnold_score(4));
    printf("rate %s %d %d\n", r.f_name, r.f_threat, (int)r.f_alive);
    printf("scale %.1f %.1f\n", v.f_x, v.f_y);
    printf("count %lld %lld\n", (long long)arnold_count((Handle *)(void *)xs, xs, 3),
           (long long)arnold_count(NULL, xs, 3));
    printf("varargs %ld\n", arnold_sum_ints(3, 10, 20, 30));
    arnold_greet("Sarah");
    return 0;
}
