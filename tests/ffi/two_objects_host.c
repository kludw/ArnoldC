/* C host of two_objects.arnoldc: two ArnoldC objects with identical
 * internal names, one runtime. */
#include <stdio.h>

#include "alpha.h"
#include "two_objects.h"

int main(void) {
    int a1 = alpha_entry();
    int b1 = beta_entry();
    int a2 = alpha_entry();
    printf("host %d %d %d\n", a1, b1, a2);
    return 0;
}
