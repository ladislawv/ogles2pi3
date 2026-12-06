/*
 * M6 presentation with GL (plan 7.2): ogles2's fullscreen 640x480 context,
 * the white bar of m6_flip drawn with GL (48 pixels wide, 480 pixels a
 * second, its place from the time), 6 seconds each way, after a second with
 * only the way's number (that many white squares at the top):
 *   5 vsync off: the screen's own bitmap (single buffer, as fast as it goes)
 *   6 vsync switched on (aglSetParams2): two screen buffers, ChangeScreenBuffer
 *   7 vsync switched off again: the single buffer back
 *   8 a new context with OGLES2_CCT_VSYNC TRUE from the start
 *   9 a context with three screen buffers (OGLES2_CCT_PISTORM_BUFFERS 3)
 *  10 a context with two screen buffers
 * Watch for a torn bar and for stutter; the frame rates are printed (the
 * squares in rows of eight). Then checks of the screen buffers, with PASS
 * and FAIL lines: a preserved colour kept through every buffer
 * (glReadPixels), and OGLES2_CCT_PISTORM_BUFFERS 4 refused.
 *  11 ENV:OGLES2/Buffers auto (the variable put back after), vsync off:
 *    light frames on one buffer, far over the refresh rate; 64 heavy ones
 *    (over a refresh each), in which the library goes to three buffers;
 *    light ones again, now held to the refresh. PASS and FAIL lines, also
 *    for a preserved colour kept through the switch. Pi 4 with
 *    VideoCore.card 2.0: elsewhere auto keeps one buffer.
 *   usage: m6_vsync [WAYS]   (WAYS: "5678", "9", "10", "11" or "all", the default)
 */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <exec/types.h>
#include <devices/timer.h>
#include <dos/var.h>
#include <graphics/displayinfo.h>
#include <cybergraphx/cybergraphics.h>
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
static struct timerequest treq;
static GLuint smooth;

#define W 640
#define H 480
#define BAR 48
#define TOP 80
#define SPEED 480
#define SECONDS 6

static const GLfloat identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

static ULONG now_us(void)
{
    struct EClockVal ev;
    ULONG f = ReadEClock(&ev);
    return (ULONG)(((unsigned long long)ev.ev_hi << 32 | ev.ev_lo) * 1000000ULL / f);
}

static GLuint link(const char *vs, const char *fs)
{
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p;
    GLint ok = 0;
    glShaderSource(v, 1, &vs, 0);
    glShaderSource(f, 1, &fs, 0);
    glCompileShader(v);
    glCompileShader(f);
    p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "a_position");
    glBindAttribLocation(p, 1, "a_color");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

/* A white rectangle in screen pixels (y down from the top). */
static void rect(int x, int y, int w, int h)
{
    GLfloat v[12];
    GLfloat x0 = (GLfloat)x / W * 2 - 1, x1 = (GLfloat)(x + w) / W * 2 - 1;
    GLfloat y0 = 1 - (GLfloat)(y + h) / H * 2, y1 = 1 - (GLfloat)y / H * 2;
    v[0] = x0; v[1] = y0; v[2] = 0;
    v[3] = x1; v[4] = y0; v[5] = 0;
    v[6] = x0; v[7] = y1; v[8] = 0;
    v[9] = x1; v[10] = y1; v[11] = 0;
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, v);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glVertexAttrib4f(1, 1, 1, 1, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* One frame: the background, the way's number, the bar at x (x < 0: none). */
static void frame(int way, int x)
{
    int i;
    glClearColor(0x20 / 255.0f, 0x30 / 255.0f, 0x40 / 255.0f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(smooth);
    for (i = 0; i < way; i++)
        rect(24 + (i % 8) * 72, 16 + (i / 8) * 32, 48, 28);
    if (x >= 0)
        rect(x, TOP, BAR, H - TOP);
    aglSwapBuffers();
}

static void way_run(int way, const char *name)
{
    ULONG t0, t, frames = 0;
    t0 = now_us();
    while ((t = now_us() - t0) < 1000000UL) /* the number alone */
        frame(way, -1);
    t0 = now_us();
    while ((t = now_us() - t0) < SECONDS * 1000000UL) {
        frame(way, (int)((unsigned long long)t * SPEED / 1000000UL % (W - BAR)));
        frames++;
    }
    printf("%s: %lu frames in %d s, %lu fps\n", name, (unsigned long)frames, SECONDS,
           (unsigned long)(frames / SECONDS));
}

/* A 640x480 mode of the pixel formats ogles2 renders (BGRA32, RGBA32), as
 * ports/ioq3-gl2's glimp finds one. */
static ULONG find_mode(void)
{
    ULONG id = (ULONG)INVALID_ID;
    while ((id = NextDisplayInfo(id)) != (ULONG)INVALID_ID) {
        ULONG f;
        if (!IsCyberModeID(id))
            continue;
        f = GetCyberIDAttr(CYBRIDATTR_PIXFMT, id);
        if ((f == PIXFMT_BGRA32 || f == PIXFMT_RGBA32) && GetCyberIDAttr(CYBRIDATTR_WIDTH, id) == W &&
            GetCyberIDAttr(CYBRIDATTR_HEIGHT, id) == H)
            return id;
    }
    return (ULONG)INVALID_ID;
}

static void *open_ctx_tags(ULONG mode, BOOL vsync, ULONG buffers, ULONG swap)
{
    ULONG err = 0;
    void *ctx = aglCreateContextTags2(&err, OGLES2_CCT_MODEID, mode, OGLES2_CCT_VSYNC, (ULONG)vsync,
                                      OGLES2_CCT_PISTORM_BUFFERS, buffers, OGLES2_CCT_PISTORM_SWAP_BEHAVIOR, swap,
                                      TAG_DONE);
    if (!ctx) {
        printf("FAIL: fullscreen context (vsync %d, %lu buffers): error %lu\n", (int)vsync,
               (unsigned long)buffers, (unsigned long)err);
        return 0;
    }
    aglMakeCurrent(ctx);
    smooth = link(smooth_vs, smooth_fs);
    glUseProgram(smooth);
    glUniformMatrix4fv(glGetUniformLocation(smooth, "u_mvp"), 1, GL_FALSE, identity);
    glViewport(0, 0, W, H);
    return ctx;
}

static void *open_ctx(ULONG mode, BOOL vsync)
{
    return open_ctx_tags(mode, vsync, 1, OGLES2_SWAP_DESTROYED);
}

static int fails;

static void check(BOOL ok, const char *what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        fails++;
}

/* A preserved colour through three screen buffers: a red frame, then six
 * frames each adding one white square without clearing (each goes into the
 * next buffer, which the library fills with the shown picture first); the
 * last picture read back must hold all six squares on red. */
static void preserved_check(ULONG mode)
{
    void *ctx = open_ctx_tags(mode, FALSE, 3, OGLES2_SWAP_PRESERVED);
    UBYTE px[4];
    int k, bad = 0;
    char msg[96];
    if (!ctx) {
        fails++;
        return;
    }
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    aglSwapBuffers();
    glUseProgram(smooth);
    for (k = 0; k < 6; k++) {
        rect(40 + k * 90, 200, 40, 40);
        aglSwapBuffers();
    }
    /* The buffer drawn into next holds the last picture (preserved). */
    for (k = 0; k < 6; k++) {
        glReadPixels(40 + k * 90 + 20, H - 220, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        if (px[0] < 200 || px[1] < 200 || px[2] < 200)
            bad++;
    }
    glReadPixels(10, H - 400, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    sprintf(msg, "3 buffers, preserved: six squares kept (%d missing), red around (%u,%u,%u)", bad,
            (unsigned)px[0], (unsigned)px[1], (unsigned)px[2]);
    check(!bad && px[0] > 200 && px[1] < 50 && px[2] < 50, msg);
    glDeleteProgram(smooth);
    aglDestroyContext(ctx);
}

static ULONG light_fps(int way, int seconds)
{
    ULONG t0 = now_us(), t, n = 0;
    while ((t = now_us() - t0) < (ULONG)seconds * 1000000UL) {
        frame(way, (int)((unsigned long long)t * SPEED / 1000000UL % (W - BAR)));
        n++;
    }
    return n / seconds;
}

/* Way 11. The heavy frames: a white square more each time without clearing,
 * then full-screen quads blended at alpha 0, which change nothing. */
#define HEAVY 64
#define QUADS 200
static void auto_check(ULONG mode)
{
    static const GLfloat full[12] = {-1, -1, 0, 1, -1, 0, -1, 1, 0, 1, 1, 0};
    char old[16], msg[128];
    LONG had = GetVar((STRPTR) "OGLES2/Buffers", (STRPTR)old, sizeof(old), GVF_GLOBAL_ONLY);
    ULONG err = 0, one, three, t0;
    UBYTE px[4];
    void *ctx;
    int k, q, bad = 0;
    SetVar((STRPTR) "OGLES2/Buffers", (STRPTR) "auto", 4, GVF_GLOBAL_ONLY);
    ctx = aglCreateContextTags2(&err, OGLES2_CCT_MODEID, mode, OGLES2_CCT_PISTORM_SWAP_BEHAVIOR,
                                OGLES2_SWAP_PRESERVED, TAG_DONE);
    if (had >= 0)
        SetVar((STRPTR) "OGLES2/Buffers", (STRPTR)old, had, GVF_GLOBAL_ONLY);
    else
        DeleteVar((STRPTR) "OGLES2/Buffers", GVF_GLOBAL_ONLY);
    if (!ctx) {
        sprintf(msg, "auto: the context (error %lu)", (unsigned long)err);
        check(FALSE, msg);
        return;
    }
    aglMakeCurrent(ctx);
    smooth = link(smooth_vs, smooth_fs);
    glUseProgram(smooth);
    glUniformMatrix4fv(glGetUniformLocation(smooth, "u_mvp"), 1, GL_FALSE, identity);
    glViewport(0, 0, W, H);
    one = light_fps(11, 3);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    aglSwapBuffers();
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    t0 = now_us();
    for (k = 0; k < HEAVY; k++) {
        rect(20 + (k % 16) * 38, 120 + (k / 16) * 60, 20, 20);
        glEnable(GL_BLEND);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, full);
        glVertexAttrib4f(1, 0, 1, 0, 0);
        for (q = 0; q < QUADS; q++)
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisable(GL_BLEND);
        aglSwapBuffers();
    }
    t0 = now_us() - t0;
    for (k = 0; k < HEAVY; k++) {
        glReadPixels(20 + (k % 16) * 38 + 10, H - (120 + (k / 16) * 60 + 10), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        if (px[0] < 200 || px[1] < 200 || px[2] < 200)
            bad++;
    }
    glReadPixels(10, H - 440, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    sprintf(msg, "auto, preserved: %d squares kept through the switch (%d missing), red around (%u,%u,%u)", HEAVY, bad,
            (unsigned)px[0], (unsigned)px[1], (unsigned)px[2]);
    check(!bad && px[0] > 200 && px[1] < 50 && px[2] < 50, msg);
    three = light_fps(11, 3);
    sprintf(msg, "auto: light frames %lu fps (one buffer), heavy ones %lu us each, light ones after them %lu fps "
            "(three: the refresh rate)", (unsigned long)one, (unsigned long)(t0 / HEAVY), (unsigned long)three);
    check(one > 200 && three <= 100, msg);
    glDeleteProgram(smooth);
    aglDestroyContext(ctx);
}

static BOOL wanted(const char *ways, const char *w)
{
    return !ways || !strcmp(ways, "all") || strstr(ways, w) != 0;
}

int main(int argc, char **argv)
{
    ULONG mode;
    void *ctx;
    const char *ways = argc > 1 ? argv[1] : 0;
    printf("ogles2 M6: presentation with GL (watch the white bar)\n");
    GfxBase = (struct GfxBase *)OpenLibrary((STRPTR) "graphics.library", 39);
    CyberGfxBase = OpenLibrary((STRPTR) "cybergraphics.library", 41);
    if (!GfxBase || !CyberGfxBase || !OGLES2Open() ||
        OpenDevice((STRPTR)TIMERNAME, UNIT_ECLOCK, &treq.tr_node, 0)) {
        printf("needs graphics 39, cybergraphics 41, timer.device and %s\n", OGLES2NAME);
        return 20;
    }
    TimerBase = treq.tr_node.io_Device;
    mode = find_mode();
    if (mode == (ULONG)INVALID_ID) {
        printf("FAIL: no 640x480 BGRA32 or RGBA32 mode\n");
        return 20;
    }
    printf("screen mode 0x%08lx\n", (unsigned long)mode);
    if (wanted(ways, "5") && (ctx = open_ctx(mode, FALSE)) != 0) {
        way_run(5, "5 ogles2, vsync off");
        aglSetParamsTags2(OGLES2_CCT_VSYNC, TRUE, TAG_DONE);
        way_run(6, "6 ogles2, vsync switched on");
        aglSetParamsTags2(OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
        way_run(7, "7 ogles2, vsync switched off again");
        glDeleteProgram(smooth);
        aglDestroyContext(ctx);
    }
    if (wanted(ways, "8") && (ctx = open_ctx(mode, TRUE)) != 0) {
        way_run(8, "8 ogles2, a context with vsync from the start");
        glDeleteProgram(smooth);
        aglDestroyContext(ctx);
    }
    if (wanted(ways, "9") && (ctx = open_ctx_tags(mode, FALSE, 3, OGLES2_SWAP_DESTROYED)) != 0) {
        way_run(9, "9 ogles2, three screen buffers");
        glDeleteProgram(smooth);
        aglDestroyContext(ctx);
    }
    if (wanted(ways, "10") && (ctx = open_ctx_tags(mode, FALSE, 2, OGLES2_SWAP_DESTROYED)) != 0) {
        way_run(10, "10 ogles2, two screen buffers");
        glDeleteProgram(smooth);
        aglDestroyContext(ctx);
    }
    if (wanted(ways, "9")) {
        ULONG err = 0;
        void *bad = aglCreateContextTags2(&err, OGLES2_CCT_MODEID, mode, OGLES2_CCT_PISTORM_BUFFERS, 4, TAG_DONE);
        char msg[80];
        sprintf(msg, "OGLES2_CCT_PISTORM_BUFFERS 4 refused with BAD_TAGS (error %lu)", (unsigned long)err);
        check(!bad && err == OGLES2_CCE_BAD_TAGS, msg);
        if (bad)
            aglDestroyContext(bad);
        preserved_check(mode);
    }
    if (wanted(ways, "11"))
        auto_check(mode);
    CloseDevice(&treq.tr_node);
    OGLES2Close();
    CloseLibrary(CyberGfxBase);
    CloseLibrary((struct Library *)GfxBase);
    printf("done\n");
    return fails ? 5 : 0;
}
