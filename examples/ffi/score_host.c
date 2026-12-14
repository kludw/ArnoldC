/* A C program using examples/ffi/score.arnoldc through its generated
 * header (arnoldc -c score.arnoldc --emit-header=score.h). The header
 * spells the record with ArnoldC's own C name, t_<module>__<Name>. */
#include <stdio.h>

#include "score.h"

typedef t_5score__4Shot Shot;

int main(void) {
    Shot shots[3] = {{20.0, 3}, {150.5, 2}, {80.0, 1}};
    Shot best;
    printf("score %d\n", arnold_score(shots[0]));
    printf("score %d\n", arnold_score(shots[1]));
    best = arnold_best(shots, 3);
    printf("best: %.1f m, %d hits\n", best.f_distance, best.f_hits);
    return 0;
}
