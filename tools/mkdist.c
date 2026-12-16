/* mkdist.c - host tool: write the release tarball (M9, decision (h)).
 *
 * Usage (from the repository root; `make dist` runs it):
 *     mkdist --prefix NAME --mtime SECONDS --out FILE.tar.gz [LIST]
 *     mkdist --gzip IN OUT          (test hook: gzip one file)
 *
 * LIST (default: standard input) names the files to pack, one
 * repository-relative path per line. mkdist sorts them (byte order),
 * drops duplicates, and writes a gzip-compressed ustar archive in which
 * every path is NAME/path, preceded by an entry for each directory.
 *
 * WHY NOT tar | gzip. The archive must be byte-identical wherever it is
 * built: tools/release.sh writes the SHA-256 of the tarball it built on the
 * maintainer's machine (macOS, bsdtar, Apple gzip) into the Homebrew
 * formula, and the CI release job builds the tarball again on Ubuntu (GNU
 * tar, GNU gzip) and uploads it. BSD and GNU tar write different headers
 * for the same files, and Apple's gzip (zlib) and GNU gzip compress the
 * same bytes differently, so the two tarballs would not match. This tool
 * writes every byte itself, so the output depends only on the file list,
 * the file contents, their executable bits, NAME and SECONDS:
 *   - ustar headers (POSIX.1-1988), long paths split into prefix and name
 *     (a path that does not fit is an error, never a GNU or pax extension);
 *   - mode 0755 for directories and for files with any executable bit,
 *     0644 for the others; uid and gid 0, empty user and group names;
 *   - every mtime SECONDS (make dist: $SOURCE_DATE_EPOCH, else the time of
 *     the last commit);
 *   - only regular files: a symbolic link, a device or a missing file in
 *     the list is an error;
 *   - two zero blocks at the end, padded to a multiple of 10240 bytes as
 *     tar does;
 *   - gzip (RFC 1952) with mtime 0, no file name, OS 3 (Unix), around a
 *     deflate stream (RFC 1951) of dynamic-Huffman blocks produced by a
 *     fixed algorithm (greedy LZ77 over hash chains, code lengths limited
 *     by frequency scaling), so any decoder reads it and the bytes never
 *     depend on a library version.
 *
 * The output is written to OUT.tmp and renamed into place. C11 plus POSIX
 * (lstat), no dependencies, built without sanitizers like tools/embed.c.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#  undef _POSIX_C_SOURCE
#  define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
_Noreturn static void fail(const char *fmt, ...);

_Noreturn static void fail(const char *fmt, ...) {
    va_list ap;
    fputs("mkdist: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) fail("out of memory");
    return q;
}

/* ---- a growable byte buffer ---------------------------------------------- */

typedef struct Buf {
    unsigned char *data;
    size_t len, cap;
} Buf;

static void buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra <= b->cap) return;
    size_t cap = b->cap ? b->cap : 65536;
    while (cap < b->len + extra) {
        if (cap > SIZE_MAX / 2) fail("archive too large");
        cap *= 2;
    }
    b->data = xrealloc(b->data, cap);
    b->cap = cap;
}

static void buf_add(Buf *b, const void *p, size_t n) {
    buf_reserve(b, n);
    if (n) memcpy(b->data + b->len, p, n);
    b->len += n;
}

static void buf_zeros(Buf *b, size_t n) {
    buf_reserve(b, n);
    memset(b->data + b->len, 0, n);
    b->len += n;
}

static void buf_byte(Buf *b, unsigned c) {
    unsigned char ch = (unsigned char)c;
    buf_add(b, &ch, 1);
}

static int read_file(const char *path, Buf *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    for (;;) {
        buf_reserve(out, 65536);
        size_t n = fread(out->data + out->len, 1, out->cap - out->len, f);
        out->len += n;
        if (n == 0) break;
    }
    int bad = ferror(f);
    if (fclose(f) != 0 || bad) return -1;
    return 0;
}

/* ---- ustar ------------------------------------------------------------------ */

#define BLOCK 512
#define RECORD 10240

/* `width - 1` octal digits and a NUL (the POSIX numeric field form). */
static void octal(char *field, size_t width, unsigned long long v) {
    size_t i = width - 1;
    field[i] = '\0';
    while (i > 0) {
        field[--i] = (char)('0' + (v & 7));
        v >>= 3;
    }
    if (v) fail("value too large for a ustar field");
}

/* Split PATH into the ustar prefix (<= 155 bytes) and name (<= 100 bytes)
 * at a '/'; the name part is as long as possible (the last split point
 * that fits). Returns 0, or -1 when no split fits. */
static int split_path(const char *path, char prefix[156], char name[101]) {
    size_t n = strlen(path);
    if (n <= 100) {
        prefix[0] = '\0';
        memcpy(name, path, n + 1);
        return 0;
    }
    for (size_t i = n; i-- > 0;) {
        if (path[i] != '/') continue;
        if (n - i - 1 > 100) return -1; /* the name part only grows */
        if (i > 155 || i == 0) continue;
        memcpy(prefix, path, i);
        prefix[i] = '\0';
        memcpy(name, path + i + 1, n - i);
        return 0;
    }
    return -1;
}

static void tar_header(Buf *tar, const char *path, char type, unsigned mode, unsigned long long size,
                       unsigned long long mtime) {
    char h[BLOCK], prefix[156], name[101];
    memset(h, 0, sizeof h);
    if (split_path(path, prefix, name) != 0) fail("path too long for a ustar archive: %s", path);
    memcpy(h + 0, name, strlen(name));          /* name[100] (not NUL-terminated at 100) */
    octal(h + 100, 8, mode);                    /* mode */
    octal(h + 108, 8, 0);                       /* uid */
    octal(h + 116, 8, 0);                       /* gid */
    octal(h + 124, 12, size);                   /* size */
    octal(h + 136, 12, mtime);                  /* mtime */
    memset(h + 148, ' ', 8);                    /* chksum: spaces while summing */
    h[156] = type;                              /* typeflag */
    memcpy(h + 257, "ustar", 6);                /* magic "ustar\0" */
    memcpy(h + 263, "00", 2);                   /* version */
    octal(h + 329, 8, 0);                       /* devmajor */
    octal(h + 337, 8, 0);                       /* devminor */
    memcpy(h + 345, prefix, strlen(prefix));    /* prefix[155] */
    unsigned long sum = 0;
    for (size_t i = 0; i < BLOCK; i++) sum += (unsigned char)h[i];
    octal(h + 148, 7, sum); /* six digits, NUL, then the space left from above */
    h[155] = ' ';
    buf_add(tar, h, BLOCK);
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The directories written so far ("a/b/", with the trailing '/'): each
 * file is preceded by an entry for every parent directory not written yet,
 * so the sorted file order puts a directory right before its first file. */
typedef struct Dirs {
    char **v;
    size_t n, cap;
} Dirs;

static int dirs_has(const Dirs *d, const char *s) {
    for (size_t i = d->n; i-- > 0;)
        if (strcmp(d->v[i], s) == 0) return 1;
    return 0;
}

static void dirs_add(Dirs *d, const char *s) {
    if (d->n == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 64;
        d->v = xrealloc(d->v, d->cap * sizeof *d->v);
    }
    size_t n = strlen(s);
    d->v[d->n] = xrealloc(NULL, n + 1);
    memcpy(d->v[d->n], s, n + 1);
    d->n++;
}

static void tar_dirs(Buf *tar, Dirs *dirs, const char *full, unsigned long long mtime) {
    size_t n = strlen(full);
    char *tmp = xrealloc(NULL, n + 2);
    for (size_t i = 0; i < n; i++) {
        if (full[i] != '/') continue;
        memcpy(tmp, full, i + 1); /* "a/b/" : directories end in '/' */
        tmp[i + 1] = '\0';
        if (dirs_has(dirs, tmp)) continue;
        tar_header(tar, tmp, '5', 0755, 0, mtime);
        dirs_add(dirs, tmp);
    }
    free(tmp);
}

static void build_tar(Buf *tar, char **paths, size_t npaths, const char *prefix, unsigned long long mtime) {
    Dirs dirs = {0};
    Buf data = {0};
    size_t plen = strlen(prefix);
    for (size_t i = 0; i < npaths; i++) {
        const char *p = paths[i];
        struct stat st;
        if (lstat(p, &st) != 0) fail("%s: %s", p, strerror(errno));
        if (!S_ISREG(st.st_mode))
            fail("%s: not a regular file (symbolic links and special files cannot go into the tarball)", p);
        size_t n = strlen(p);
        char *full = xrealloc(NULL, plen + 1 + n + 1);
        memcpy(full, prefix, plen);
        full[plen] = '/';
        memcpy(full + plen + 1, p, n + 1);
        tar_dirs(tar, &dirs, full, mtime);
        data.len = 0;
        if (read_file(p, &data) != 0) fail("%s: %s", p, strerror(errno));
        tar_header(tar, full, '0', (st.st_mode & 0111) ? 0755 : 0644, data.len, mtime);
        buf_add(tar, data.data, data.len);
        if (data.len % BLOCK) buf_zeros(tar, BLOCK - data.len % BLOCK);
        free(full);
    }
    buf_zeros(tar, 2 * BLOCK);
    if (tar->len % RECORD) buf_zeros(tar, RECORD - tar->len % RECORD);
    for (size_t i = 0; i < dirs.n; i++) free(dirs.v[i]);
    free(dirs.v);
    free(data.data);
}

/* ---- deflate (RFC 1951) ---------------------------------------------------- */

typedef struct Bits {
    Buf *out;
    uint64_t acc;
    unsigned n;
} Bits;

static void bits_put(Bits *b, unsigned value, unsigned count) {
    b->acc |= (uint64_t)value << b->n;
    b->n += count;
    while (b->n >= 8) {
        buf_byte(b->out, (unsigned)(b->acc & 0xff));
        b->acc >>= 8;
        b->n -= 8;
    }
}

static void bits_flush(Bits *b) {
    if (b->n) buf_byte(b->out, (unsigned)(b->acc & 0xff));
    b->acc = 0;
    b->n = 0;
}

/* Huffman codes are sent most significant bit first. */
static void bits_code(Bits *b, unsigned code, unsigned len) {
    unsigned r = 0;
    for (unsigned i = 0; i < len; i++) r |= ((code >> i) & 1u) << (len - 1 - i);
    bits_put(b, r, len);
}

static const unsigned short LEN_BASE[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                            31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const unsigned char LEN_EXTRA[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                            2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const unsigned short DIST_BASE[30] = {1,    2,    3,    4,    5,    7,     9,     13,    17,  25,
                                             33,   49,   65,   97,   129,  193,   257,   385,   513, 769,
                                             1025, 1537, 2049, 3073, 4097, 6145,  8193,  12289, 16385, 24577};
static const unsigned char DIST_EXTRA[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                             6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const unsigned char CL_ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

static unsigned len_code(unsigned len) {
    unsigned c = 28;
    while (LEN_BASE[c] > len) c--;
    return c;
}

static unsigned dist_code(unsigned dist) {
    unsigned c = 29;
    while (DIST_BASE[c] > dist) c--;
    return c;
}

/* Code lengths for FREQ[0..n) limited to LIMIT bits: plain Huffman (the
 * two-queue construction over the symbols sorted by frequency, ties by
 * symbol number), and while the longest code is too long, halve every
 * nonzero frequency (keeping it nonzero) and rebuild. Symbols with
 * frequency 0 get length 0. At least two symbols must be nonzero. */
typedef struct Node {
    unsigned long long freq;
    int left, right; /* -1 for a leaf */
    int sym;
} Node;

static void depths(const Node *nodes, int i, unsigned d, unsigned char *lens) {
    if (nodes[i].left < 0) {
        lens[nodes[i].sym] = (unsigned char)(d ? d : 1);
        return;
    }
    depths(nodes, nodes[i].left, d + 1, lens);
    depths(nodes, nodes[i].right, d + 1, lens);
}

static void huffman_lengths(const unsigned *freq_in, int n, unsigned limit, unsigned char *lens) {
    unsigned long long freq[300];
    int syms[300];
    Node nodes[600];
    for (int i = 0; i < n; i++) freq[i] = freq_in[i];
    for (;;) {
        int m = 0;
        for (int i = 0; i < n; i++) {
            lens[i] = 0;
            if (freq[i]) syms[m++] = i;
        }
        if (m < 2) fail("internal error: Huffman tree with fewer than two symbols");
        /* insertion sort by (frequency, symbol): m <= 286 */
        for (int i = 1; i < m; i++) {
            int s = syms[i], j = i;
            while (j > 0 && freq[syms[j - 1]] > freq[s]) {
                syms[j] = syms[j - 1];
                j--;
            }
            syms[j] = s;
        }
        /* leaves 0..m-1 in order, internal nodes appended in order of
         * creation (their frequencies are non-decreasing: two queues) */
        int nn = 0;
        for (int i = 0; i < m; i++) nodes[nn++] = (Node){freq[syms[i]], -1, -1, syms[i]};
        int qa = 0, qb = m; /* heads of the leaf queue and the internal queue */
        while (nn - qb + (m - qa) > 1) {
            int pick[2];
            for (int k = 0; k < 2; k++) {
                if (qa < m && (qb >= nn || nodes[qa].freq <= nodes[qb].freq)) pick[k] = qa++;
                else pick[k] = qb++;
            }
            nodes[nn] = (Node){nodes[pick[0]].freq + nodes[pick[1]].freq, pick[0], pick[1], -1};
            nn++;
        }
        depths(nodes, nn - 1, 0, lens);
        unsigned maxlen = 0;
        for (int i = 0; i < n; i++)
            if (lens[i] > maxlen) maxlen = lens[i];
        if (maxlen <= limit) return;
        for (int i = 0; i < n; i++)
            if (freq[i]) freq[i] = (freq[i] + 1) / 2;
    }
}

/* Canonical codes from lengths (RFC 1951 3.2.2). */
static void canonical(const unsigned char *lens, int n, unsigned *codes) {
    unsigned count[16] = {0}, next[16];
    for (int i = 0; i < n; i++) count[lens[i]]++;
    count[0] = 0;
    unsigned code = 0;
    for (int b = 1; b < 16; b++) {
        code = (code + count[b - 1]) << 1;
        next[b] = code;
    }
    for (int i = 0; i < n; i++)
        if (lens[i]) codes[i] = next[lens[i]]++;
}

/* One LZ77 symbol: a literal (dist 0, lit = byte) or a match. */
typedef struct Sym {
    unsigned short litlen; /* literal byte, or match length 3..258 */
    unsigned short dist;   /* 0 for a literal */
} Sym;

static void at_least_two(unsigned *freq, int n) {
    int used = 0;
    for (int i = 0; i < n; i++) used += freq[i] != 0;
    for (int i = 0; i < n && used < 2; i++)
        if (!freq[i]) {
            freq[i] = 1;
            used++;
        }
}

static void write_block(Bits *bits, const Sym *syms, size_t n, int final) {
    unsigned lfreq[286] = {0}, dfreq[30] = {0};
    for (size_t i = 0; i < n; i++) {
        if (syms[i].dist == 0) lfreq[syms[i].litlen]++;
        else {
            lfreq[257 + len_code(syms[i].litlen)]++;
            dfreq[dist_code(syms[i].dist)]++;
        }
    }
    lfreq[256] = 1; /* end of block */
    /* every tree gets at least two used symbols (decoders reject some
     * one-code trees); the extra codes are simply never sent */
    at_least_two(lfreq, 286);
    at_least_two(dfreq, 30);
    unsigned char llen[286], dlen[30];
    unsigned lcode[286] = {0}, dcode[30] = {0};
    huffman_lengths(lfreq, 286, 15, llen);
    huffman_lengths(dfreq, 30, 15, dlen);
    canonical(llen, 286, lcode);
    canonical(dlen, 30, dcode);
    int hlit = 286, hdist = 30;
    while (hlit > 257 && llen[hlit - 1] == 0) hlit--;
    while (hdist > 1 && dlen[hdist - 1] == 0) hdist--;

    /* the code lengths of both trees as one sequence, run-length coded */
    unsigned char all[316];
    int na = 0;
    for (int i = 0; i < hlit; i++) all[na++] = llen[i];
    for (int i = 0; i < hdist; i++) all[na++] = dlen[i];
    unsigned char rle[316];
    unsigned char rle_extra[316];
    int nr = 0;
    for (int i = 0; i < na;) {
        int run = 1;
        while (i + run < na && all[i + run] == all[i]) run++;
        if (all[i] == 0 && run >= 3) {
            int r = run > 138 ? 138 : run;
            if (r >= 11) {
                rle[nr] = 18;
                rle_extra[nr++] = (unsigned char)(r - 11);
            } else {
                rle[nr] = 17;
                rle_extra[nr++] = (unsigned char)(r - 3);
            }
            i += r;
        } else if (all[i] != 0 && run >= 4) {
            rle[nr] = all[i];
            rle_extra[nr++] = 0;
            int r = run - 1 > 6 ? 6 : run - 1;
            rle[nr] = 16;
            rle_extra[nr++] = (unsigned char)(r - 3);
            i += 1 + r;
        } else {
            rle[nr] = all[i];
            rle_extra[nr++] = 0;
            i++;
        }
    }
    unsigned cfreq[19] = {0};
    for (int i = 0; i < nr; i++) cfreq[rle[i]]++;
    at_least_two(cfreq, 19);
    unsigned char clen[19];
    unsigned ccode[19] = {0};
    huffman_lengths(cfreq, 19, 7, clen);
    canonical(clen, 19, ccode);
    int hclen = 19;
    while (hclen > 4 && clen[CL_ORDER[hclen - 1]] == 0) hclen--;

    bits_put(bits, final ? 1u : 0u, 1);
    bits_put(bits, 2, 2); /* dynamic Huffman */
    bits_put(bits, (unsigned)(hlit - 257), 5);
    bits_put(bits, (unsigned)(hdist - 1), 5);
    bits_put(bits, (unsigned)(hclen - 4), 4);
    for (int i = 0; i < hclen; i++) bits_put(bits, clen[CL_ORDER[i]], 3);
    for (int i = 0; i < nr; i++) {
        bits_code(bits, ccode[rle[i]], clen[rle[i]]);
        if (rle[i] == 16) bits_put(bits, rle_extra[i], 2);
        else if (rle[i] == 17) bits_put(bits, rle_extra[i], 3);
        else if (rle[i] == 18) bits_put(bits, rle_extra[i], 7);
    }
    for (size_t i = 0; i < n; i++) {
        if (syms[i].dist == 0) {
            bits_code(bits, lcode[syms[i].litlen], llen[syms[i].litlen]);
        } else {
            unsigned lc = len_code(syms[i].litlen), dc = dist_code(syms[i].dist);
            bits_code(bits, lcode[257 + lc], llen[257 + lc]);
            if (LEN_EXTRA[lc]) bits_put(bits, syms[i].litlen - LEN_BASE[lc], LEN_EXTRA[lc]);
            bits_code(bits, dcode[dc], dlen[dc]);
            if (DIST_EXTRA[dc]) bits_put(bits, syms[i].dist - DIST_BASE[dc], DIST_EXTRA[dc]);
        }
    }
    bits_code(bits, lcode[256], llen[256]);
}

#define WSIZE 32768u
#define WMASK (WSIZE - 1)
#define HBITS 15
#define HSIZE (1u << HBITS)
#define MAX_CHAIN 128
#define MIN_MATCH 3
#define MAX_MATCH 258
#define BLOCK_SYMS 32768
#define NONE UINT32_MAX

static unsigned hash3(const unsigned char *p) {
    return ((unsigned)p[0] << 10 ^ (unsigned)p[1] << 5 ^ (unsigned)p[2]) & (HSIZE - 1);
}

static void deflate_buf(const unsigned char *in, size_t n, Buf *out) {
    if (n > UINT32_MAX - WSIZE) fail("archive too large");
    uint32_t *head = xrealloc(NULL, HSIZE * sizeof *head);
    uint32_t *prev = xrealloc(NULL, WSIZE * sizeof *prev);
    for (size_t i = 0; i < HSIZE; i++) head[i] = NONE;
    for (size_t i = 0; i < WSIZE; i++) prev[i] = NONE;
    Sym *syms = xrealloc(NULL, BLOCK_SYMS * sizeof *syms);
    size_t ns = 0;
    Bits bits = {out, 0, 0};
    size_t pos = 0;
#define INSERT(p)                                     \
    do {                                              \
        unsigned h_ = hash3(in + (p));                \
        prev[(p) & WMASK] = head[h_];                 \
        head[h_] = (uint32_t)(p);                     \
    } while (0)
    while (pos < n) {
        unsigned best_len = 0, best_dist = 0;
        if (pos + MIN_MATCH <= n) {
            unsigned h = hash3(in + pos);
            uint32_t cur = head[h];
            unsigned chain = MAX_CHAIN;
            size_t maxlen = n - pos < MAX_MATCH ? n - pos : MAX_MATCH;
            while (cur != NONE && chain-- > 0 && pos - cur <= WSIZE) {
                const unsigned char *a = in + cur, *b = in + pos;
                if (a[best_len] == b[best_len] && a[0] == b[0]) {
                    size_t l = 0;
                    while (l < maxlen && a[l] == b[l]) l++;
                    if (l > best_len) {
                        best_len = (unsigned)l;
                        best_dist = (unsigned)(pos - cur);
                        if (l == maxlen) break;
                    }
                }
                uint32_t nx = prev[cur & WMASK];
                if (nx == NONE || nx >= cur) break;
                cur = nx;
            }
        }
        if (best_len >= MIN_MATCH) {
            syms[ns++] = (Sym){(unsigned short)best_len, (unsigned short)best_dist};
            for (size_t k = 0; k < best_len; k++)
                if (pos + k + MIN_MATCH <= n) INSERT(pos + k);
            pos += best_len;
        } else {
            syms[ns++] = (Sym){in[pos], 0};
            if (pos + MIN_MATCH <= n) INSERT(pos);
            pos++;
        }
        if (ns == BLOCK_SYMS) {
            write_block(&bits, syms, ns, pos == n);
            ns = 0;
        }
    }
#undef INSERT
    if (ns > 0 || n == 0) write_block(&bits, syms, ns, 1);
    bits_flush(&bits);
    free(head);
    free(prev);
    free(syms);
}

/* ---- gzip (RFC 1952) ---------------------------------------------------------- */

static uint32_t crc32_of(const unsigned char *p, size_t n) {
    static uint32_t table[256];
    static int ready;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = 1;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void put32le(Buf *b, uint32_t v) {
    for (int i = 0; i < 4; i++) buf_byte(b, (v >> (8 * i)) & 0xff);
}

static void gzip_buf(const Buf *in, Buf *out) {
    static const unsigned char hdr[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
    buf_add(out, hdr, sizeof hdr);
    deflate_buf(in->data, in->len, out);
    put32le(out, crc32_of(in->data, in->len));
    put32le(out, (uint32_t)(in->len & 0xFFFFFFFFu));
}

static void write_atomic(const char *path, const Buf *b) {
    size_t n = strlen(path);
    char *tmp = xrealloc(NULL, n + 5);
    memcpy(tmp, path, n);
    memcpy(tmp + n, ".tmp", 5);
    FILE *f = fopen(tmp, "wb");
    if (!f) fail("%s: %s", tmp, strerror(errno));
    int bad = b->len && fwrite(b->data, 1, b->len, f) != b->len;
    if (fclose(f) != 0) bad = 1;
    if (bad) {
        remove(tmp);
        fail("%s: write failed", tmp);
    }
    if (rename(tmp, path) != 0) {
        remove(tmp);
        fail("%s: %s", path, strerror(errno));
    }
    free(tmp);
}

/* ---- driver ----------------------------------------------------------------- */

static void usage(void) {
    fputs("usage: mkdist --prefix NAME --mtime SECONDS --out FILE.tar.gz [LIST]\n"
          "       mkdist --gzip IN OUT\n",
          stderr);
    exit(2);
}

int main(int argc, char **argv) {
    const char *prefix = NULL, *outp = NULL, *list = NULL, *mtime_s = NULL;
    if (argc == 4 && strcmp(argv[1], "--gzip") == 0) {
        Buf in = {0}, out = {0};
        if (read_file(argv[2], &in) != 0) fail("%s: %s", argv[2], strerror(errno));
        gzip_buf(&in, &out);
        write_atomic(argv[3], &out);
        free(in.data);
        free(out.data);
        return 0;
    }
    for (int a = 1; a < argc; a++) {
        if (strcmp(argv[a], "--prefix") == 0 && a + 1 < argc) prefix = argv[++a];
        else if (strcmp(argv[a], "--out") == 0 && a + 1 < argc) outp = argv[++a];
        else if (strcmp(argv[a], "--mtime") == 0 && a + 1 < argc) mtime_s = argv[++a];
        else if (argv[a][0] != '-' && !list) list = argv[a];
        else usage();
    }
    if (!prefix || !outp || !mtime_s || !*prefix || strchr(prefix, '/')) usage();
    char *end;
    errno = 0;
    unsigned long long mtime = strtoull(mtime_s, &end, 10);
    if (errno || *end || end == mtime_s || mtime_s[0] == '-') fail("--mtime: not a number of seconds: %s", mtime_s);

    Buf text = {0};
    if (list) {
        if (read_file(list, &text) != 0) fail("%s: %s", list, strerror(errno));
    } else {
        for (;;) {
            buf_reserve(&text, 65536);
            size_t n = fread(text.data + text.len, 1, text.cap - text.len, stdin);
            text.len += n;
            if (n == 0) break;
        }
        if (ferror(stdin)) fail("reading the file list: %s", strerror(errno));
    }
    buf_byte(&text, '\0');
    char **paths = NULL;
    size_t np = 0, cap = 0;
    for (char *s = (char *)text.data; *s;) {
        char *nl = strchr(s, '\n');
        if (nl) *nl = '\0';
        size_t n = strlen(s);
        if (n && s[n - 1] == '\r') s[--n] = '\0';
        if (n) {
            if (s[0] == '/' || strstr(s, "..") == s || strstr(s, "/../") || strcmp(s, ".") == 0)
                fail("%s: not a plain repository-relative path", s);
            if (np == cap) {
                cap = cap ? cap * 2 : 1024;
                paths = xrealloc(paths, cap * sizeof *paths);
            }
            paths[np++] = s;
        }
        if (!nl) break;
        s = nl + 1;
    }
    if (np == 0) fail("the file list is empty");
    qsort(paths, np, sizeof *paths, cmp_str);
    size_t w = 0;
    for (size_t i = 0; i < np; i++)
        if (w == 0 || strcmp(paths[w - 1], paths[i]) != 0) paths[w++] = paths[i];
    np = w;

    Buf tar = {0}, gz = {0};
    build_tar(&tar, paths, np, prefix, mtime);
    gzip_buf(&tar, &gz);
    write_atomic(outp, &gz);
    fprintf(stderr, "mkdist: %s: %zu files, %zu bytes (%zu uncompressed)\n", outp, np, gz.len, tar.len);
    free(paths);
    free(text.data);
    free(tar.data);
    free(gz.data);
    return 0;
}
