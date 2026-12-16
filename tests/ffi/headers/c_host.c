/* a C host of an ArnoldC object, through its --emit-header header
 * (tests/ffi/headers/check_headers.sh, M9 review): api_bail and api_die are
 * @noreturn exports, so these non-void functions need no return after the
 * call under -Wall -Werror (-Wreturn-type). Exits with the status the
 * ArnoldC side passes to exit: 3 through api_die's exported wrapper. */
#include "api.h"
#include <stdio.h>
static int keep(int x) {
    if (x) return x;
    api_bail(1);
}
static int keep2(int x) {
    if (x) return x;
    api_die(3);
}
int main(int argc, char **argv) {
    (void)argv;
    printf("C %d\n", keep(argc));
    fflush(stdout);
    return keep2(0) + keep(0);
}
