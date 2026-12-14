/* The host of examples/ffi/two: two ArnoldC objects, one runtime. */
#include <stdio.h>

#include "alpha.h"
#include "beta.h"

int main(void) {
    int a1 = alpha_report();
    int b1 = beta_report();
    int a2 = alpha_report();
    printf("alpha %d, beta %d\n", a1 + a2 - 1, b1);
    return 0;
}
