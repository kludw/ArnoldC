/* harness.c - the case runner of dogfood/bf2c/tests/run.sh (M9 decision
 * (d3)). Starting a process costs a few milliseconds, and the driver checks
 * well over a thousand runs, so the runs and their comparisons happen here,
 * in one process, instead of in a shell loop of cmp / expr calls.
 *
 *   harness LIST          (an absolute path)
 *
 * LIST has one case per line, fields separated by tabs:
 *
 *   NAME DIR STDIN WANT-OUT WANT-ERR WANT-STATUS K [ARG...]
 *
 * The case runs in DIR with stdin from the file STDIN; its stdout and
 * stderr must equal the files WANT-OUT and WANT-ERR byte for byte, and its
 * exit status must be WANT-STATUS (a death by signal s counts as 128 + s).
 * K >= 0 calls the K-th compiled Brainfuck program, bf_programs[K] (the
 * table run.sh generates for the batch build), in a forked child; K == -1
 * executes ARG... (ARG[0] a path). A sanitizer report in stderr or a status
 * of 99 fails the case whatever was expected. Failures are printed as
 * `FAIL: NAME: why`; the last line is `harness: P passed, F failed`, and the
 * exit status is 1 when a case failed.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern int (*const bf_programs[])(void);
extern const int bf_program_count;

#define MAX_FIELDS 32

static char *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    size_t cap = 0, len = 0;
    if (!f) return NULL;
    for (;;) {
        size_t got;
        if (len == cap) {
            char *nb = realloc(buf, cap ? cap * 2 : 4096);
            if (!nb) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = nb;
            cap = cap ? cap * 2 : 4096;
        }
        got = fread(buf + len, 1, cap - len, f);
        len += got;
        if (got == 0) break;
    }
    fclose(f);
    *n = len;
    return buf ? buf : calloc(1, 1);
}

/* do the files a and b hold the same bytes? */
static int same(const char *a, const char *b, char *why, size_t why_n) {
    size_t na = 0, nb = 0;
    char *pa = slurp(a, &na), *pb = slurp(b, &nb);
    int ok = pa && pb && na == nb && memcmp(pa, pb, na) == 0;
    if (!pa || !pb) snprintf(why, why_n, "cannot read %s", pa ? b : a);
    else if (!ok) snprintf(why, why_n, "%s (%lu bytes) differs from %s (%lu bytes)", b, (unsigned long)nb, a,
                           (unsigned long)na);
    free(pa);
    free(pb);
    return ok;
}

static int sanitizer_report(const char *path) {
    size_t n = 0;
    char *p = slurp(path, &n);
    int found = 0;
    if (p) {
        char *z = realloc(p, n + 1);
        if (z) {
            p = z;
            p[n] = 0;
            found = strstr(p, "Sanitizer") != NULL || strstr(p, "runtime error:") != NULL;
        }
        free(p);
    }
    return found;
}

static void show(const char *path) {
    size_t n = 0, i, line = 0;
    char *p = slurp(path, &n);
    if (!p || n == 0) {
        free(p);
        return;
    }
    fputs("  | ", stdout);
    for (i = 0; i < n && line < 10; i++) {
        putchar(p[i]);
        if (p[i] == '\n') {
            line++;
            if (i + 1 < n && line < 10) fputs("  | ", stdout);
        }
    }
    if (n && p[n - 1] != '\n') putchar('\n');
    free(p);
}

int main(int argc, char **argv) {
    char *list, *next, *line, out_path[4096], err_path[4096];
    size_t list_n = 0;
    long passed = 0, failed = 0;
    if (argc != 2) {
        fprintf(stderr, "usage: harness LIST\n");
        return 2;
    }
    /* the outputs of a case go to LIST.out and LIST.err (LIST is absolute:
       every case changes into its own directory) */
    list_n = strlen(argv[1]);
    if (argv[1][0] != '/' || list_n + 5 > sizeof out_path) {
        fprintf(stderr, "harness: LIST must be an absolute path (of at most %d bytes)\n", (int)sizeof out_path - 5);
        return 2;
    }
    memcpy(out_path, argv[1], list_n);
    memcpy(out_path + list_n, ".out", 5);
    memcpy(err_path, argv[1], list_n);
    memcpy(err_path + list_n, ".err", 5);
    /* the whole list is read first: a child that calls exit() flushes the
       stdio streams it inherited, and for an input stream that moves the
       offset of the file description it shares with the parent */
    list = slurp(argv[1], &list_n);
    if (!list || !(list = realloc(list, list_n + 1))) {
        fprintf(stderr, "harness: cannot read %s\n", argv[1]);
        return 2;
    }
    list[list_n] = 0;
    for (line = list; *line; line = next) {
        char *field[MAX_FIELDS], *s = line, why[8400];
        int nf = 0, k, want, status, ok;
        pid_t pid;
        next = line + strcspn(line, "\n");
        if (*next) *next++ = 0;
        if (!*line) continue;
        while (nf < MAX_FIELDS - 1) {
            field[nf++] = s;
            s = strchr(s, '\t');
            if (!s) break;
            *s++ = 0;
        }
        field[nf] = NULL;
        if (nf < 7) {
            printf("FAIL: harness: malformed line in %s\n", argv[1]);
            failed++;
            continue;
        }
        k = atoi(field[6]);
        want = atoi(field[5]);
        if (k >= bf_program_count || (k < 0 && nf < 8)) {
            printf("FAIL: %s: no program to run\n", field[0]);
            failed++;
            continue;
        }
        fflush(stdout);
        pid = fork();
        if (pid < 0) {
            perror("harness: fork");
            return 2;
        }
        if (pid == 0) {
            int in = open(field[2], O_RDONLY);
            int out = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            int err = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (in < 0 || out < 0 || err < 0 || chdir(field[1]) != 0) _exit(98);
            dup2(in, 0);
            dup2(out, 1);
            dup2(err, 2);
            close(in);
            close(out);
            close(err);
            if (k >= 0) exit(bf_programs[k]());
            execv(field[7], &field[7]);
            fprintf(stderr, "harness: cannot run %s: %s\n", field[7], strerror(errno));
            _exit(97);
        }
        if (waitpid(pid, &status, 0) < 0) {
            perror("harness: waitpid");
            return 2;
        }
        status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        ok = 1;
        if (status == 99 || sanitizer_report(err_path)) {
            snprintf(why, sizeof why, "sanitizer report (status %d)", status);
            ok = 0;
        } else if (status != want) {
            snprintf(why, sizeof why, "exit status %d, expected %d", status, want);
            ok = 0;
        } else if (!same(field[3], out_path, why, sizeof why) || !same(field[4], err_path, why, sizeof why)) {
            ok = 0;
        }
        if (ok) {
            passed++;
        } else {
            failed++;
            printf("FAIL: %s: %s\n", field[0], why);
            show(err_path);
        }
    }
    free(list);
    printf("harness: %ld passed, %ld failed\n", passed, failed);
    return failed ? 1 : 0;
}
