/* print_dict.c - print the fuzzing dictionary (fuzz_dict.h) in libFuzzer's
 * -dict format: one "quoted" entry per line, '"' and '\' escaped, bytes
 * outside printable ASCII as \xNN. A host tool of `make fuzz` (M8).
 */
#include <stdio.h>

#include "fuzz_dict.h"

int main(void) {
    size_t i;
    for (i = 0; i < FUZZ_DICT_COUNT; i++) {
        const unsigned char *p = (const unsigned char *)fuzz_dict[i];
        putchar('"');
        for (; *p; p++) {
            if (*p == '"' || *p == '\\') printf("\\%c", *p);
            else if (*p < 32 || *p > 126) printf("\\x%02X", *p);
            else putchar(*p);
        }
        printf("\"\n");
    }
    return 0;
}
