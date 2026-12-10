/*
 * Where the binner keeps its tile state (GitHub issue 7 of ogles2; plan 13):
 * v3d_start_binning_commands set the enable of CT0QTS on bit 25 instead of
 * bit 1, so the GPU never took the library's address. Pi 4 (V3D 4.2) only.
 *
 * Steps 1 to 5 submit binning lists of their own (a frame without draws)
 * straight to the GPU, with the "V3D 4.2 submit" lock held, and look which
 * of two buffers filled with a pattern the binner wrote:
 *   1  an address written without the enable bit (as the library did), on
 *      the GPU as this program finds it
 *   2  an address written with the enable bit (bit 1)
 *   3  then another one without it: does the binner stay with the first?
 *   4  an address with the enable bit that no binning used, then one without
 *      it: does the register write alone move the binner?
 *   5  after a reset of the V3D core: is the address forgotten? And is the
 *      tile state then at physical address 0? (the 68k does not see that
 *      memory, so the GPU's TFU copies it; it is only read)
 *   5b a small binning with address 0 enabled, after one with A: is a
 *      program without the fix then back at address 0, as after switching
 *      the Pi on? And what does it cost?
 * Steps 6 and 7 have ogles2.library draw between them:
 *   6  another program's address is in force, the library draws a frame:
 *      is the other program's buffer written? (issue 7)
 *   7  after the library's frame a program without the fix bins: which
 *      address is in force then? (CT0QTS as the library left it)
 * At the end the core is reset again, so that the binner does not keep the
 * address of memory given back.
 *   usage: m9_tilestate
 * Nothing appears on the screen. RESULT lines are what was measured; PASS
 * and FAIL lines are checks of the library (steps 6 and 7).
 */
#include <stdio.h>
#include <string.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <exec/semaphores.h>
#include <graphics/gfx.h>
#include <cybergraphx/cybergraphics.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <proto/timer.h>
#include <proto/ogles2.h>
#include "../common/smooth_shaders.h"

struct GfxBase *GfxBase;
struct Library *CyberGfxBase;
struct Device *TimerBase;
extern struct ExecBase *SysBase;
static struct timerequest timer_req;

/* ---- the V3D's registers (v3dcore/hw/v3d_regs.h), little-endian ---- */
#define LE32(x) __builtin_bswap32(x)
#define REG(a) (*(volatile ULONG *)(a))
#define HUB 0xF2C00000UL
#define CORE 0xF2C04000UL
#define IDENT0 REG(CORE + 0x000)
#define L2TCACTL REG(CORE + 0x030)
#define L2TFLSTA REG(CORE + 0x034)
#define L2TFLEND REG(CORE + 0x038)
#define SLCACTL REG(CORE + 0x024)
#define INT_STS REG(CORE + 0x050)
#define INT_CLR REG(CORE + 0x058)
#define CT0CS REG(CORE + 0x100)
#define CT0CA REG(CORE + 0x110)
#define BFC REG(CORE + 0x134)
#define CT0QTS REG(CORE + 0x15C)
#define CT0QBA REG(CORE + 0x160)
#define CT0QEA REG(CORE + 0x168)
#define CT0QMA REG(CORE + 0x170)
#define CT0QMS REG(CORE + 0x174)
#define BPOS REG(CORE + 0x30C)
#define PCTRC REG(CORE + 0x670)
#define PCTRE REG(CORE + 0x674)
#define MMU_CTL REG(CORE + 0x1200)
#define TFU_CS REG(HUB + 0x400)
#define TFU_ICFG REG(HUB + 0x408)
#define TFU_IIA REG(HUB + 0x40C)
#define TFU_ICA REG(HUB + 0x410)
#define TFU_IIS REG(HUB + 0x414)
#define TFU_IUA REG(HUB + 0x418)
#define TFU_IOA REG(HUB + 0x41C)
#define TFU_IOS REG(HUB + 0x420)
#define TFU_COEF0 REG(HUB + 0x424)
#define PM_GRAFX REG(0xF210010CUL)
#define ASB_S REG(0xF2C11008UL)
#define ASB_M REG(0xF2C1100CUL)
#define PASSWORD 0x0000005AUL /* these three pre-swapped, as in v3d_regs.h */
#define PM_V3DRSTN 0x40000000UL
#define ASB_REQ_STOP 0x01000000UL
#define ASB_ACK 0x02000000UL

#define QTS_ENABLE 2UL /* Linux: V3D_CLE_CT0QTS_ENABLE, BIT(1) */

#define W 640 /* 10 x 8 tiles of 64 x 64: 20480 bytes of tile state */
#define H 480
#define STATE_BYTES (80UL * 256)
#define BUF_BYTES 32768UL /* and what the TFU copies: 64 x 128 RGBA8 */
#define ALLOC_BYTES (512UL * 1024)
#define PATTERN 0xA5C3F00DUL

static struct SignalSemaphore *lock;
static ULONG *buf_a, *buf_b, *image_ref, *image_low, *image_before;
static UBYTE *talloc, *list;
static int failures;

static ULONG now_ms(void)
{
    struct timeval tv;
    GetSysTime(&tv);
    return tv.tv_secs * 1000UL + tv.tv_micro / 1000UL;
}

/* Fast RAM the GPU reaches (the Pi's, from 0x01000000 up), 4096-aligned;
 * the raw block in *raw. */
static void *gpu_alloc(ULONG bytes, APTR *raw)
{
    UBYTE *p = AllocVec(bytes + 4096, MEMF_FAST | MEMF_PUBLIC | MEMF_CLEAR);
    *raw = p;
    if (!p || (ULONG)p < 0x01000000UL || (ULONG)p >= 0xF0000000UL)
        return 0;
    return (void *)(((ULONG)p + 4095) & ~4095UL);
}

static BOOL tfu_copy(ULONG src, ULONG *dst);

static void clean_caches(void)
{
    CacheClearE(0, ~0UL, CACRF_ClearD);
}

static void fill(ULONG *b)
{
    ULONG i;
    for (i = 0; i < BUF_BYTES / 4; i++)
        b[i] = PATTERN;
    clean_caches();
}

/* Words of b that no longer hold the pattern, and the last one's offset. */
static ULONG written(const ULONG *b, ULONG *last)
{
    ULONG i, n = 0;
    clean_caches();
    *last = 0;
    for (i = 0; i < BUF_BYTES / 4; i++)
        if (b[i] != PATTERN) {
            n++;
            *last = i * 4;
        }
    return n;
}

static void report(const char *name, const ULONG *b)
{
    ULONG last, n = written(b, &last);
    if (n)
        printf("   buffer %s at 0x%08lx: WRITTEN, %lu words, the last at +%lu (tile state: %lu bytes); "
               "first %08lx %08lx %08lx %08lx\n",
               name, (unsigned long)b, (unsigned long)n, (unsigned long)last, (unsigned long)STATE_BYTES,
               (unsigned long)b[0], (unsigned long)b[1], (unsigned long)b[2], (unsigned long)b[3]);
    else
        printf("   buffer %s at 0x%08lx: untouched\n", name, (unsigned long)b);
}

static BOOL touched(const ULONG *b)
{
    ULONG last;
    return written(b, &last) != 0;
}

/* The core's reset line, as v3dcore's v3d_gpu_reset. */
static BOOL gpu_reset(void)
{
    ULONG n;
    ASB_M = ASB_M | PASSWORD | ASB_REQ_STOP;
    for (n = 0; n < 1000000 && !(ASB_M & ASB_ACK); n++)
        ;
    ASB_S = ASB_S | PASSWORD | ASB_REQ_STOP;
    for (n = 0; n < 1000000 && !(ASB_S & ASB_ACK); n++)
        ;
    PM_GRAFX = (PM_GRAFX & ~PM_V3DRSTN) | PASSWORD;
    Delay(1);
    PM_GRAFX = PM_GRAFX | PASSWORD | PM_V3DRSTN;
    Delay(1);
    ASB_S = (ASB_S | PASSWORD) & ~ASB_REQ_STOP;
    for (n = 0; n < 1000000 && (ASB_S & ASB_ACK); n++)
        ;
    ASB_M = (ASB_M | PASSWORD) & ~ASB_REQ_STOP;
    for (n = 0; n < 1000000 && (ASB_M & ASB_ACK); n++)
        ;
    PCTRE = PCTRC = LE32((1UL << (30 - 16)) - 1);
    PCTRE = LE32(LE32(PCTRE) | 0x80000000UL);
    return LE32(IDENT0) == 0x04443356UL;
}

static void invalidate(void)
{
    L2TFLSTA = 0;
    L2TFLEND = ~0UL;
    L2TCACTL = 0x01000000UL;
    SLCACTL = 0x0F0F0F0FUL;
}

/* A binning of a w x h frame without draws, its tile lists from alloc on
 * (the tile state holds their addresses' low bits, so another alloc gives
 * another state); CT0QTS is the caller's. */
static UBYTE *build_list(UBYTE *p, ULONG w, ULONG h)
{
    *p++ = 119; /* number of layers */
    *p++ = 0;
    *p++ = 120; /* tile binning mode: 64-byte blocks, one 32-bit target */
    *p++ = 0;
    *p++ = 0;
    *p++ = 0;
    *p++ = 0;
    *p++ = (w - 1) & 255;
    *p++ = (w - 1) >> 8;
    *p++ = (h - 1) & 255;
    *p++ = (h - 1) >> 8;
    *p++ = 19; /* flush the VCD cache */
    *p++ = 92; /* occlusion query counter: none */
    *p++ = 0;
    *p++ = 0;
    *p++ = 0;
    *p++ = 0;
    *p++ = 6; /* start tile binning */
    *p++ = 4; /* flush */
    return p;
}

static BOOL bin_frame(ULONG w, ULONG h, UBYTE *alloc)
{
    UBYTE *p = build_list(list, w, h);
    ULONG before, t0;
    clean_caches();
    invalidate();
    before = LE32(BFC) & 255;
    BPOS = 0;
    CT0QMA = LE32((ULONG)alloc);
    CT0QMS = LE32(ALLOC_BYTES / 2);
    CT0QBA = LE32((ULONG)list);
    CT0QEA = LE32((ULONG)p);
    t0 = now_ms();
    while ((LE32(BFC) & 255) == before) {
        if (now_ms() - t0 > 1000) {
            printf("   the binning did not finish: CT0CS %08lx CT0CA %08lx INT %08lx; the GPU reset\n",
                   (unsigned long)LE32(CT0CS), (unsigned long)LE32(CT0CA), (unsigned long)LE32(INT_STS));
            gpu_reset();
            return FALSE;
        }
    }
    INT_CLR = INT_STS;
    return TRUE;
}

/* Parking as the library would: a list written once (by the caller, its
 * cache line cleaned then), no cache work, bytes of allocation memory.
 * Returns the polls it took, or -1: an error, out of memory, no end. */
static LONG park(UBYTE *start, UBYTE *end, UBYTE *alloc, ULONG bytes)
{
    ULONG before = LE32(BFC) & 255;
    LONG n;
    BPOS = 0;
    CT0QMA = LE32((ULONG)alloc);
    CT0QMS = LE32(bytes);
    CT0QTS = LE32(0 | QTS_ENABLE);
    CT0QBA = LE32((ULONG)start);
    CT0QEA = LE32((ULONG)end);
    for (n = 0; (LE32(BFC) & 255) == before; n++)
        if (n > 1000000 || (LE32(INT_STS) & 4) || (CT0CS & 0x08000000UL))
            return -1;
    INT_CLR = INT_STS;
    return n;
}

static BOOL bin_from(UBYTE *alloc)
{
    if (!bin_frame(W, H, alloc))
        return FALSE;
    Delay(1); /* its last writes in memory */
    return TRUE;
}

static BOOL bin(void)
{
    return bin_from(talloc);
}

/* The tile state of a binning with alloc, read through the TFU into
 * image_ref, and how much of it is in the copy of physical 0 (image_low):
 * of *state words, the number returned. Leaves buffer A in force. */
static ULONG at_zero(UBYTE *alloc, ULONG *state)
{
    ULONG i, same = 0;
    *state = 0;
    fill(buf_a);
    CT0QTS = LE32((ULONG)buf_a | QTS_ENABLE);
    if (!bin_from(alloc) || !tfu_copy((ULONG)buf_a, image_ref))
        return 0;
    for (i = 0; i < BUF_BYTES / 4; i++)
        if (image_ref[i] != PATTERN) {
            (*state)++;
            same += image_ref[i] == image_low[i];
        }
    return same;
}

/* 32 KB of physical memory from src through the TFU (as a 64 x 128 image,
 * so in its tiled order: only for comparing one copy with another). */
static BOOL tfu_copy(ULONG src, ULONG *dst)
{
    ULONG before, t0;
    memset(dst, 0, BUF_BYTES);
    clean_caches();
    before = (LE32(TFU_CS) >> 16) & 255;
    TFU_IIA = LE32(src);
    TFU_IIS = LE32(64);
    TFU_ICA = 0;
    TFU_IUA = 0;
    TFU_IOA = LE32((ULONG)dst | (6UL << 3)); /* UIF, no XOR */
    TFU_IOS = LE32((128UL << 16) | 64);
    TFU_COEF0 = 0;
    TFU_ICFG = LE32(4UL << 9); /* RGBA8, raster in */
    t0 = now_ms();
    while (((LE32(TFU_CS) >> 16) & 255) == before)
        if (now_ms() - t0 > 1000) {
            TFU_CS = LE32(0x80000000UL);
            printf("   the TFU did not finish copying from 0x%08lx\n", (unsigned long)src);
            return FALSE;
        }
    Delay(1);
    clean_caches();
    return TRUE;
}

static ULONG differ(const ULONG *a, const ULONG *b)
{
    ULONG i, n = 0;
    for (i = 0; i < BUF_BYTES / 4; i++)
        n += a[i] != b[i];
    return n;
}

static ULONG qts(void)
{
    return LE32(CT0QTS);
}

static const GLfloat identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
static const GLfloat tri_pos[9] = {-0.8f, -0.8f, 0.0f, 0.8f, -0.8f, 0.0f, 0.0f, 0.8f, 0.0f};
static const GLfloat tri_col[12] = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1};
static struct BitMap *bm;
static struct RastPort rp;
static GLint loc_pos, loc_col;

static void *open_ctx(void)
{
    ULONG err = 0;
    GLuint vs, fs, prog;
    GLint ok = 0;
    const char *s1 = smooth_vs, *s2 = smooth_fs;
    void *ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, TAG_DONE);
    if (!ctx) {
        printf("cannot create a context (error %lu)\n", (unsigned long)err);
        return 0;
    }
    aglMakeCurrent(ctx);
    vs = glCreateShader(GL_VERTEX_SHADER);
    fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(vs, 1, &s1, 0);
    glShaderSource(fs, 1, &s2, 0);
    glCompileShader(vs);
    glCompileShader(fs);
    prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok)
        printf("the program did not link: the frame is only cleared\n");
    glUseProgram(prog);
    loc_pos = glGetAttribLocation(prog, "a_position");
    loc_col = glGetAttribLocation(prog, "a_color");
    glUniformMatrix4fv(glGetUniformLocation(prog, "u_mvp"), 1, GL_FALSE, identity);
    return ctx;
}

static BOOL draw_frame(void)
{
    ULONG c;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glVertexAttribPointer(loc_pos, 3, GL_FLOAT, GL_FALSE, 0, tri_pos);
    glEnableVertexAttribArray(loc_pos);
    glVertexAttribPointer(loc_col, 4, GL_FLOAT, GL_FALSE, 0, tri_col);
    glEnableVertexAttribArray(loc_col);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    aglSwapBuffers();
    glFinish();
    c = ReadRGBPixel(&rp, W / 2, H / 2) & 0xFFFFFF;
    return c != 0;
}

/* Is the address in free memory (or in none)? */
static BOOL is_free(ULONG addr)
{
    struct MemHeader *mh;
    struct MemChunk *mc;
    BOOL r = TRUE;
    Forbid();
    for (mh = (struct MemHeader *)SysBase->MemList.lh_Head; mh->mh_Node.ln_Succ;
         mh = (struct MemHeader *)mh->mh_Node.ln_Succ) {
        if (addr < (ULONG)mh->mh_Lower || addr >= (ULONG)mh->mh_Upper)
            continue;
        r = FALSE;
        for (mc = mh->mh_First; mc; mc = mc->mc_Next)
            if (addr >= (ULONG)mc && addr < (ULONG)mc + mc->mc_Bytes)
                r = TRUE;
    }
    Permit();
    return r;
}

static void check(BOOL ok, const char *what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static void steps(void **ctx)
{
    ULONG left, state, same, changed, t0, i;
    UBYTE *other = talloc + ALLOC_BYTES / 2;
    BOOL sticks, moved, forgot, low, ok;

    ObtainSemaphore(lock);
    printf("GPU as found: CT0QTS %08lx, MMU_CTL %08lx\n", (unsigned long)qts(), (unsigned long)LE32(MMU_CTL));

    printf("1  address A written without the enable bit, the GPU as found\n");
    fflush(stdout);
    fill(buf_a);
    fill(buf_b);
    tfu_copy(0, image_before);
    CT0QTS = LE32((ULONG)buf_a);
    if (!bin())
        goto out;
    report("A", buf_a);
    tfu_copy(0, image_low);
    printf("   physical 0 to 0x7fff: %lu words changed by this binning\n",
           (unsigned long)differ(image_before, image_low));
    printf("RESULT 1: without the enable bit the binner %s the address\n", touched(buf_a) ? "USES" : "ignores");

    printf("2  address A with the enable bit (bit 1)\n");
    fflush(stdout);
    fill(buf_a);
    CT0QTS = LE32((ULONG)buf_a | QTS_ENABLE);
    if (!bin())
        goto out;
    report("A", buf_a);
    printf("   CT0QTS reads %08lx\n", (unsigned long)qts());
    printf("RESULT 2: with bit 1 the binner %s the address\n", touched(buf_a) ? "uses" : "does NOT use");

    printf("3  then address B without the enable bit\n");
    fflush(stdout);
    fill(buf_a);
    fill(buf_b);
    CT0QTS = LE32((ULONG)buf_b);
    if (!bin())
        goto out;
    report("A", buf_a);
    report("B", buf_b);
    sticks = touched(buf_a);
    printf("RESULT 3: the binner %s\n", sticks ? "stays with the last address that had the enable bit (A)"
                                              : "does not stay with the last enabled address");

    printf("4  address B with the enable bit, no binning; then A without it\n");
    fflush(stdout);
    fill(buf_a);
    fill(buf_b);
    CT0QTS = LE32((ULONG)buf_b | QTS_ENABLE);
    CT0QTS = LE32((ULONG)buf_a);
    if (!bin())
        goto out;
    report("A", buf_a);
    report("B", buf_b);
    moved = touched(buf_b);
    printf("RESULT 4: the register write alone %s the binner\n", moved ? "moves" : "does NOT move");

    printf("5  after a reset of the core, address A without the enable bit\n");
    fflush(stdout);
    ok = gpu_reset();
    printf("   reset: %s; CT0QTS reads %08lx\n", ok ? "the core answers" : "NO ANSWER", (unsigned long)qts());
    fill(buf_a);
    fill(buf_b);
    tfu_copy(0, image_before);
    CT0QTS = LE32((ULONG)buf_a);
    if (!bin_from(other))
        goto out;
    report("A", buf_a);
    report("B", buf_b);
    forgot = !touched(buf_a) && !touched(buf_b);
    tfu_copy(0, image_low);
    same = at_zero(other, &state);
    changed = differ(image_before, image_low);
    low = state && same == state && changed;
    printf("   physical 0 to 0x7fff: %lu words changed by this binning; %lu of its tile state's %lu words are there\n",
           (unsigned long)changed, (unsigned long)same, (unsigned long)state);
    printf("RESULT 5: the reset %s the address; the tile state is then %s\n", forgot ? "forgets" : "does NOT forget",
           low ? "written at physical address 0" : "not at physical address 0");

    printf("5b address A in force, then a 64x64 binning with address 0 enabled (\"parking\")\n");
    fflush(stdout);
    CT0QTS = LE32((ULONG)buf_a | QTS_ENABLE);
    if (!bin())
        goto out;
    CT0QTS = LE32(0 | QTS_ENABLE);
    if (!bin_frame(64, 64, talloc))
        goto out;
    fill(buf_a);
    fill(buf_b);
    CT0QTS = LE32((ULONG)buf_b); /* a program without the fix: two, with different states */
    if (!bin())
        goto out;
    tfu_copy(0, image_before);
    if (!bin_from(other))
        goto out;
    report("A", buf_a);
    tfu_copy(0, image_low);
    changed = differ(image_before, image_low);
    low = !touched(buf_a) && !touched(buf_b) && changed;
    printf("   physical 0 to 0x7fff: %lu words changed by the next program's binning\n", (unsigned long)changed);
    {
        static const ULONG sizes[] = {262144, 16384, 12288, 8192, 4096};
        UBYTE *plist = list + 2048, *pend = build_list(plist, 64, 64);
        ULONG *pool = (ULONG *)other, k, w, last;
        clean_caches();
        invalidate();
        for (k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
            LONG polls = 0, p1 = 0, bad = 0;
            fill(pool); /* 32 KB of it */
            t0 = now_ms();
            for (i = 0; i < 20000 && !bad; i++) {
                p1 = park(plist, pend, other, sizes[k]);
                bad = p1 < 0;
                polls += p1;
            }
            t0 = now_ms() - t0;
            if (bad) {
                printf("   parking with %lu bytes of allocation memory: FAILED at %lu (CT0CS %08lx INT %08lx); reset\n",
                       (unsigned long)sizes[k], (unsigned long)i, (unsigned long)LE32(CT0CS),
                       (unsigned long)LE32(INT_STS));
                gpu_reset();
                continue;
            }
            w = written(pool, &last);
            printf("   parking with %lu bytes of allocation memory: 20000 in %lu ms, %lu ns each, %ld polls; "
                   "%lu words of it written, the last at +%lu\n",
                   (unsigned long)sizes[k], (unsigned long)t0, (unsigned long)(t0 * 50), (long)(polls / 20000),
                   (unsigned long)w, (unsigned long)last);
        }
        /* One such parking, 12 KB, the list written above: is A, in force
         * before it, left alone by the next program? (no reset between) */
        CT0QTS = LE32((ULONG)buf_a | QTS_ENABLE);
        if (!bin() || park(plist, pend, other, 12288) < 0)
            goto out;
        fill(buf_a);
        fill(buf_b);
        tfu_copy(0, image_before);
        CT0QTS = LE32((ULONG)buf_b);
        if (!bin()) /* talloc: address 0 has other's state till now (and step 7 bins with other) */
            goto out;
        tfu_copy(0, image_low);
        changed = differ(image_before, image_low);
        low = low && changed && !touched(buf_a) && !touched(buf_b);
        printf("   after one with the list written once and 12 KB: A %s, physical 0 %lu words changed\n",
               touched(buf_a) ? "WRITTEN" : "untouched", (unsigned long)changed);
    }
    printf("RESULT 5b: parking %s the binner back to physical address 0, as after switching on\n",
           low ? "moves" : "does NOT move");

    printf("6  address B in force (another program's), then a frame by ogles2.library\n");
    fflush(stdout);
    CT0QTS = LE32((ULONG)buf_b | QTS_ENABLE);
    if (!bin())
        goto out;
    fill(buf_b);
    ReleaseSemaphore(lock);
    printf("   the frame: %s\n", draw_frame() ? "drawn" : "NOT drawn");
    ObtainSemaphore(lock);
    report("B", buf_b);
    printf("   CT0QTS reads %08lx\n", (unsigned long)qts());
    check(!touched(buf_b), "the library's binning leaves another program's tile state alone (issue 7)");

    printf("7  the library's context closed, then a binning by a program without the fix\n");
    fflush(stdout);
    left = qts();
    ReleaseSemaphore(lock);
    aglDestroyContext(*ctx);
    *ctx = 0;
    ObtainSemaphore(lock);
    if (left & QTS_ENABLE) {
        printf("   the library left 0x%08lx in force: %s\n", (unsigned long)(left & ~63UL),
               !(left & ~63UL) ? "physical 0" : is_free(left & ~63UL) ? "free memory now" : "memory in use");
        check(!(left & ~63UL) || !is_free(left & ~63UL), "the address left in force is not in free memory");
        if ((left & ~63UL) && is_free(left & ~63UL)) {
            printf("   (the binning left out: it would write into that memory)\n");
            goto out;
        }
    } else {
        printf("   CT0QTS has no enabled address\n");
    }
    fill(buf_b);
    CT0QTS = LE32((ULONG)buf_b);
    if (!bin_from(other))
        goto out;
    tfu_copy(0, image_low);
    i = touched(buf_b);
    same = at_zero(other, &state);
    printf("   its tile state: %lu of %lu words at physical 0%s\n", (unsigned long)same, (unsigned long)state,
           i ? "; buffer B, of the program before the library, WRITTEN" : "");
    check(state && same == state && !i, "a program without the fix, after the library, bins at physical 0");

out:
    /* Nothing may stay pointing into the buffers freed below. */
    ok = gpu_reset();
    printf("end: reset: %s; CT0QTS reads %08lx\n", ok ? "the core answers" : "NO ANSWER", (unsigned long)qts());
    ReleaseSemaphore(lock);
}

int main(void)
{
    APTR raw[7];
    void *ctx;
    int i;
    /* The package's library, whatever LIBS: has (at the same version
     * OGLES2Open takes the installed one): in memory first. */
    struct Library *own = OpenLibrary((STRPTR) "PROGDIR:libs/ogles2.library", 0);
    printf("ogles2 M9: the binner's tile state address (Pi 4)\n");
    for (i = 0; i < 7; i++)
        raw[i] = 0;
    GfxBase = (struct GfxBase *)OpenLibrary((STRPTR) "graphics.library", 39);
    CyberGfxBase = OpenLibrary((STRPTR) "cybergraphics.library", 41);
    if (!GfxBase || !CyberGfxBase ||
        OpenDevice((STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)&timer_req, 0) || !OGLES2Open()) {
        printf("needs graphics 39, cybergraphics 41, timer.device and %s\n", OGLES2NAME);
        return 20;
    }
    TimerBase = timer_req.tr_node.io_Device;
    printf("library: %s", (const char *)OGLES2Base->lib_IdString);
    if (!strchr((const char *)OGLES2Base->lib_IdString, '\n'))
        printf("\n");
    if (own != OGLES2Base)
        printf("WARNING: not the copy in PROGDIR:libs/\n");
    bm = AllocBitMap(W, H, 32, BMF_MINPLANES | BMF_SPECIALFMT | SHIFT_PIXFMT(PIXFMT_BGRA32), 0);
    if (!bm) {
        printf("cannot allocate a %dx%d bitmap\n", W, H);
        return 20;
    }
    InitRastPort(&rp);
    rp.BitMap = bm;
    buf_a = gpu_alloc(BUF_BYTES, &raw[0]);
    buf_b = gpu_alloc(BUF_BYTES, &raw[1]);
    image_ref = gpu_alloc(BUF_BYTES, &raw[2]);
    image_low = gpu_alloc(BUF_BYTES, &raw[3]);
    image_before = gpu_alloc(BUF_BYTES, &raw[4]);
    talloc = gpu_alloc(ALLOC_BYTES, &raw[5]);
    list = gpu_alloc(4096, &raw[6]);
    ctx = open_ctx(); /* the library powers the GPU on and makes the lock */
    Forbid();
    lock = FindSemaphore((STRPTR) "V3D 4.2 submit");
    Permit();
    if (!ctx || !lock) {
        printf("no context, or no \"V3D 4.2 submit\" lock: not a Pi 4 card; nothing measured\n");
        failures++;
    } else if (LE32(IDENT0) != 0x04443356UL) {
        printf("not a V3D 4.2 (IDENT0 %08lx): nothing measured\n", (unsigned long)LE32(IDENT0));
        failures++;
    } else if (!buf_a || !buf_b || !image_ref || !image_low || !image_before || !talloc || !list) {
        printf("no fast memory the GPU reaches: nothing measured\n");
        failures++;
    } else {
        steps(&ctx);
    }
    if (ctx)
        aglDestroyContext(ctx);
    for (i = 0; i < 7; i++)
        if (raw[i])
            FreeVec(raw[i]);
    FreeBitMap(bm);
    OGLES2Close();
    if (own)
        CloseLibrary(own);
    CloseDevice((struct IORequest *)&timer_req);
    CloseLibrary(CyberGfxBase);
    CloseLibrary((struct Library *)GfxBase);
    printf("done, %d failed\n", failures);
    return failures ? 5 : 0;
}
