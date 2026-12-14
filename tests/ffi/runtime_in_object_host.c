/* C host of runtime_in_object.arnoldc: the second call panics. */
#include <stdio.h>

#include "runtime_in_object.h"

int main(void) {
    printf("host got %d\n", arnold_divide(10, 4));
    printf("host got %d\n", arnold_divide(1, 0));
    return 0;
}
