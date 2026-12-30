/* POM68K — guest side of jit_bench_compute (GPLv3, see LICENSE).
 * Eight small programs, each a kind of work an application does. Built by
 * tests/compute/build.sh with the Retro68 compiler into kernels.h; the host
 * program needs neither the compiler nor a ROM. No library, no Toolbox. */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;
typedef long i32;

#define MAILBOX ((volatile u32*)0x400)    /* laps, result, error; [3]: kernel; [4]: 68040 */
#define NOINLINE __attribute__((noinline))

static u8 bytes[16384], bytes2[16384];
static i32 longs[2048];
static u32 seed;

static u32 next(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

void* memcpy(void* d, const void* s, unsigned long n) { u8* a = d; const u8* b = s; while (n--) *a++ = *b++; return d; }
void* memset(void* d, int c, unsigned long n) { u8* a = d; while (n--) *a++ = (u8)c; return d; }

/* 0: a sieve, byte stores with a stride */
static u32 sieve(void) {
    u32 i, k, n = 0;
    for (i = 0; i < sizeof bytes; i++) bytes[i] = 1;
    for (i = 2; i < sizeof bytes; i++)
        if (bytes[i]) { n++; for (k = i + i; k < sizeof bytes; k += i) bytes[k] = 0; }
    return n;
}

/* 1: records and strings, small functions: what Dhrystone does */
struct Record { struct Record* next; int kind; i32 value; char name[32]; };
static struct Record records[16];
static NOINLINE int same(const char* a, const char* b) { while (*a && *a == *b) { a++; b++; } return *a - *b; }
static NOINLINE void copy(char* d, const char* s) { while ((*d++ = *s++)) {} }
static NOINLINE i32 weigh(struct Record* r, i32 add) {
    if (r->kind == 2) r->value += add; else if (r->kind == 3) r->value -= add; else r->kind = 2;
    return r->value;
}
static u32 record(void) {
    int i, lap; i32 sum = 0;
    for (i = 0; i < 16; i++) {
        records[i].next = &records[(i + 5) & 15]; records[i].kind = i & 3; records[i].value = i;
        copy(records[i].name, "DHRYSTONE PROGRAM, SOME STR"); records[i].name[20] = (char)('A' + i);
    }
    for (lap = 0; lap < 200; lap++) {
        struct Record* r = &records[lap & 15]; struct Record* n = r->next;
        *n = *r; n->next = &records[(lap + 7) & 15];
        if (same(r->name, records[(lap + 3) & 15].name) > 0) sum += weigh(n, lap); else sum -= weigh(r, 3);
    }
    return (u32)sum;
}

/* 2: quicksort, recursion and compares of longs */
static NOINLINE void sort(i32* lo, i32* hi) {
    while (lo < hi) {
        i32 *i = lo, *j = hi, pivot = lo[(hi - lo) >> 1], t;
        do {
            while (*i < pivot) i++;
            while (*j > pivot) j--;
            if (i <= j) { t = *i; *i++ = *j; *j-- = t; }
        } while (i <= j);
        if (j - lo < hi - i) { sort(lo, j); lo = i; } else { sort(i, hi); hi = j; }
    }
}
static u32 quick(void) {
    int i; u32 h = 0;
    for (i = 0; i < 2048; i++) longs[i] = (i32)next();
    sort(longs, longs + 2047);
    for (i = 0; i < 2048; i += 64) h = h * 31 + (u32)longs[i];
    return h;
}

/* 3: integer matrices and fixed point: MULS.L, MULS.W, DIVS */
static i32 ma[24][24], mb[24][24], mc[24][24];
static u32 matrix(void) {
    int i, j, k; u32 h = 0; const short* s = (const short*)ma; i32 fixed = 0;
    for (i = 0; i < 24; i++) for (j = 0; j < 24; j++) { ma[i][j] = i * 7 - j; mb[i][j] = i + j * 3; }
    for (i = 0; i < 24; i++) for (j = 0; j < 24; j++) {
        i32 t = 0;
        for (k = 0; k < 24; k++) t += ma[i][k] * mb[k][j];
        mc[i][j] = t;
    }
    for (i = 0; i < 1000; i++) fixed += ((i32)s[i] * s[i + 1]) >> 3;
    for (i = 0; i < 24; i++) h = h * 33 + (u32)(mc[i][23 - i] / (i + 3));
    return h + (u32)fixed;
}

/* 4: a 1-bit blit that shifts and masks, as QuickDraw's */
static u32 blit(void) {
    int y, x, shift; u32 h = 0;
    u32* src = (u32*)bytes; u32* dst = (u32*)bytes2;
    for (x = 0; x < 4096; x++) src[x] = 0x12345678UL * (u32)x;
    for (shift = 1; shift < 16; shift += 3)
        for (y = 0; y < 64; y++) {
            const u32* s = src + y * 16; u32* d = dst + y * 20; u32 carry = 0;
            for (x = 0; x < 15; x++) { u32 v = *s++; *d = (*d & 0x0F0F0F0FUL) ^ (carry | v >> shift); d++; carry = v << (32 - shift); }
        }
    for (x = 0; x < 1024; x += 32) h = (h << 1 | h >> 31) ^ dst[x];
    return h;
}

/* 5: a byte-code machine: a switch, tables of words, a stack */
static u32 machine(void) {
    static const u8 code[] = { 0,9, 1,0,0,1, 2, 3, 4,0, 5, 6,3, 7, 1,0,3,0, 8, 9,2 };
    i32 stack[16], *sp = stack, acc = 1, left = 3000; const u8* pc = code;
    *sp = 0;
    while (left-- > 0) {
        switch (*pc++) {
            case 0: *++sp = *pc++; break;
            case 1: acc += (i32)(((u32)pc[0] << 16) | (u16)(pc[1] << 8 | pc[2])); pc += 3; break;
            case 2: acc ^= *sp; break;
            case 3: acc = (acc << 3) - acc; break;
            case 4: acc += longs[(acc ^ *pc++) & 255]; break;
            case 5: *sp += acc & 15; break;
            case 6: longs[acc & 255] = acc + *pc++; break;
            case 7: if (acc & 1) acc = ~acc; break;
            case 8: acc -= *sp--; break;
            default: pc = code; if (sp > stack + 8) sp = stack; break;
        }
    }
    return (u32)acc;
}

/* 6: a table-driven checksum and a run-length packer */
static u32 table[256];
static u32 pack(void) {
    u32 i, k, c = ~0UL; u8* out = bytes2; const u8* in = bytes; const u8* end = bytes + 8192;
    for (i = 0; i < 256; i++) { u32 v = i; for (k = 0; k < 8; k++) v = v & 1 ? v >> 1 ^ 0xEDB88320UL : v >> 1; table[i] = v; }
    for (i = 0; i < 8192; i++) bytes[i] = (u8)(i * i >> 9);
    for (i = 0; i < 8192; i++) c = table[(c ^ bytes[i]) & 255] ^ c >> 8;
    while (in < end) {
        const u8* run = in; while (in < end && *in == *run && in - run < 127) in++;
        if (in - run > 2) { *out++ = (u8)(257 - (in - run)); *out++ = *run; }
        else { *out++ = (u8)(in - run - 1); while (run < in) *out++ = *run++; }
    }
    return c + (u32)(out - bytes2);
}

/* 7: floating point: a rotation, a polynomial, a division (68882 or 68040) */
static double points[64][3];
static u32 floats(void) {
    int i, lap; double c = 0.8, s = 0.6, sum = 0;
    for (i = 0; i < 64; i++) { points[i][0] = i; points[i][1] = 64 - i; points[i][2] = i * 0.25; }
    for (lap = 0; lap < 10; lap++)
        for (i = 0; i < 64; i++) {
            double x = points[i][0], y = points[i][1], z = points[i][2];
            points[i][0] = x * c - y * s; points[i][1] = x * s + y * c;
            sum += ((z * 0.125 + 0.5) * z + 1.0) / (x * x + 1.0);
        }
    /* (a cast is FINTRZ, which the 68040 leaves to software) */
    sum *= 16.0;
    __asm__("fmove%.l %1,%0" : "=d"(i) : "f"(sum));
    return (u32)i;
}

void work(void) {
    static u32 (*const kernels[])(void) = { sieve, record, quick, matrix, blit, machine, pack, floats };
    u32 (*const kernel)(void) = kernels[MAILBOX[3] & 7];
    seed = 0x2F6E2B1;
    for (;;) { MAILBOX[1] = MAILBOX[1] * 5 + kernel(); MAILBOX[0]++; }
}

/* The MMU as a Macintosh has it: 4 KB pages, RAM as it is */
void tables(void) {
    u32 i, k; u32* t = (u32*)0x20000;
    if (!MAILBOX[4]) {                                /* 68030: 1 024 regions of 4 MB, 1 024 pages */
        for (i = 0; i < 1024; i++) t[i] = i << 22 | 0x41;                   /* a page, kept out of the caches */
        for (k = 0; k < 2; k++) {
            u32* p = (u32*)(0x21000 + (k << 12)); t[k] = (u32)p | 2;
            for (i = 0; i < 1024; i++) p[i] = k << 22 | i << 12 | 0x19;     /* used, modified */
        }
        MAILBOX[8] = 0x7FFF0002UL; MAILBOX[9] = 0x20000; MAILBOX[10] = 0x80C0AA00UL;
    } else {                                          /* 68040: 32 MB, 256 KB, 4 KB */
        for (i = 0; i < 128; i++) { t[i] = 0; ((u32*)0x20200)[i] = 0; }
        t[0] = 0x20202;
        for (k = 0; k < 32; k++) {
            u32* p = (u32*)(0x21000 + (k << 8)); ((u32*)0x20200)[k] = (u32)p | 2;
            for (i = 0; i < 64; i++) p[i] = k << 18 | i << 12 | 0x39;       /* used, modified, copy back */
        }
    }
}
