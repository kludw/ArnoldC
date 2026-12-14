/* C host of args_in_object.arnoldc: no ar_rt_init, so std/os.args() is empty. */
#include <stdio.h>

#include "args_in_object.h"

int main(void) {
    int n = arnold_arg_count();
    printf("args in the object: %d\n", n);
    return 0;
}
