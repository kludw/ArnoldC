/* C host of callbacks_and_host_data.arnoldc. */
#include <stdio.h>

#include "callbacks_and_host_data.h"

int host_counter = 5;
const char *host_name = "skynet";
const int host_limit = 1000;

int host_twice(int x);
int host_twice(int x) { return 2 * x; }

static int square(int x) { return x * x; }

int main(void) {
    printf("%d\n", arnold_apply(square, 3));
    printf("%d\n", arnold_apply(square, 4));
    printf("counter %d len %zu\n", host_counter, arnold_name_len());
    return 0;
}
