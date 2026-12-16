/* elapsed.c - a tiny wall-clock timer for the dogfood/json big-input test
 * (tests/run.sh compiles it with $CC into the scratch directory; POSIX sh
 * has no portable sub-second clock, and make test must not need python).
 *
 *   elapsed TIMEFILE CMD [ARG...]
 *
 * runs CMD (searched in PATH; stdin, stdout and stderr inherited), writes
 * the elapsed wall-clock time in seconds ("%.3f\n") to TIMEFILE and exits
 * with CMD's exit status (128 + N when it was killed by signal N, 127 when
 * it could not be started, 2 on a usage error). */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
    double start, secs;
    pid_t pid;
    int st = 0;
    FILE *f;
    if (argc < 3) {
        fprintf(stderr, "usage: elapsed TIMEFILE CMD [ARG...]\n");
        return 2;
    }
    start = now();
    pid = fork();
    if (pid < 0) {
        perror("elapsed: fork");
        return 127;
    }
    if (pid == 0) {
        execvp(argv[2], argv + 2);
        perror("elapsed: exec");
        _exit(127);
    }
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) {
            perror("elapsed: waitpid");
            return 127;
        }
    }
    secs = now() - start;
    f = fopen(argv[1], "w");
    if (!f) {
        perror("elapsed: TIMEFILE");
        return 2;
    }
    fprintf(f, "%.3f\n", secs);
    fclose(f);
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return 127;
}
