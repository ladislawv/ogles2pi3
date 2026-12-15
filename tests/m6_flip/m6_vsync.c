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
 *    for a preserved colour kept through the switch, and for frames in
 *    which a program loads, which do not count. Pi 4 with
 *    VideoCore.card 2.0: elsewhere auto keeps one buffer.
 *  12 checks, with three buffers and with auto, in a window that is all of a
 *    private screen (SDL2's full screen): the context moved there from an
 *    ordinary window and back, twice, the screen put behind the Workbench and
 *    in front again; swaps with nothing drawn while auto changes the buffers;
 *    and a preserved colour's whole picture read back after each swap.
 *   usage: m6_vsync [WAYS]   (WAYS: "5678", "9", "10", "11", "12" or "all", the default)
 */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <exec/types.h>
#include <devices/timer.h>
#include <dos/var.h>
#include <graphics/displayinfo.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>
#include <proto/timer.h>
#include <proto/ogles2.h>
#include "../common/smooth_shaders.h"

struct GfxBase *GfxBase;
struct IntuitionBase *IntuitionBase;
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

/* Whether auto goes to three buffers on this GPU: the Pi 4's only. The Pi 3's
 * GL_RENDERER, "VideoCore IV V3D 2.1", has "V3D" in it too. */
static int auto_flips(void)
{
    return strstr((const char *)glGetString(GL_RENDERER), "VideoCore IV") == 0;
}

/* What way 11 expects after heavy frames: the refresh rate with three buffers, one
 * buffer's on a GPU where auto stays at one. */
static int after_heavy(ULONG fps)
{
    return auto_flips() ? fps <= 100 : fps > 200;
}

/* A context with ENV:OGLES2/Buffers auto, the variable put back. */
static void *open_auto(ULONG mode)
{
    char old[16], msg[64];
    LONG had = GetVar((STRPTR) "OGLES2/Buffers", (STRPTR)old, sizeof(old), GVF_GLOBAL_ONLY);
    ULONG err = 0;
    void *ctx;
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
        return 0;
    }
    aglMakeCurrent(ctx);
    smooth = link(smooth_vs, smooth_fs);
    glUseProgram(smooth);
    glUniformMatrix4fv(glGetUniformLocation(smooth, "u_mvp"), 1, GL_FALSE, identity);
    glViewport(0, 0, W, H);
    return ctx;
}

/* Way 11. The heavy frames: a white square more each time without clearing,
 * then full-screen quads blended at alpha 0, which change nothing. */
#define HEAVY 64
#define QUADS 200
static void auto_check(ULONG mode)
{
    static const GLfloat full[12] = {-1, -1, 0, 1, -1, 0, -1, 1, 0, 1, 1, 0};
    char msg[128];
    ULONG one, three, t0;
    UBYTE px[4];
    void *ctx;
    int k, q, bad = 0;
    if (!(ctx = open_auto(mode)))
        return;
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
            "(%s)", (unsigned long)one, (unsigned long)(t0 / HEAVY), (unsigned long)three,
            auto_flips() ? "three: the refresh rate" : "one buffer");
    check(one > 200 && after_heavy(three), msg);
    glDeleteProgram(smooth);
    aglDestroyContext(ctx);
}

/* Way 11: n frames of at least us each; tex 1: each makes a texture, 2: each
 * gives the one it has a new image. */
static void slow_frames(int n, ULONG us, int tex)
{
    static UBYTE img[16 * 16 * 4];
    static GLuint names[400];
    int k;
    glGenTextures(n, names);
    for (k = 0; k < n; k++) {
        ULONG t0 = now_us();
        if (tex) {
            glBindTexture(GL_TEXTURE_2D, names[tex == 1 ? k : 0]);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
        }
        while (now_us() - t0 < us)
            ;
        frame(11, k);
    }
    glDeleteTextures(n, names);
}

/* Way 11: frames in which a program loads leave auto on one buffer (light
 * frames far over the refresh rate after them); slow ones that give the same
 * texture a new image (an emulator, a film) do not, nor does a program that
 * makes a texture in every frame. */
static void load_check(ULONG mode)
{
    ULONG made, files, same;
    char msg[160];
    void *ctx = open_auto(mode);
    if (!ctx)
        return;
    slow_frames(40, 30000, 1);
    made = light_fps(11, 1);
    slow_frames(24, 120000, 0);
    files = light_fps(11, 1);
    sprintf(msg, "auto, loading: light frames %lu fps after 40 of 30 ms with a new texture each, %lu after 24 of "
            "120 ms (one buffer)", (unsigned long)made, (unsigned long)files);
    check(made > 200 && files > 200, msg);
    slow_frames(40, 30000, 2);
    same = light_fps(11, 1);
    sprintf(msg, "auto: light frames %lu fps after 40 of 30 ms with the same texture (%s)", (unsigned long)same,
            auto_flips() ? "three" : "one buffer");
    check(after_heavy(same), msg);
    glDeleteProgram(smooth);
    aglDestroyContext(ctx);
    if (!(ctx = open_auto(mode)))
        return;
    slow_frames(300, 20000, 1);
    same = light_fps(11, 1);
    sprintf(msg, "auto: light frames %lu fps after 300 of 20 ms with a new texture each (%s)", (unsigned long)same,
            auto_flips() ? "three" : "one buffer");
    check(after_heavy(same) && glGetError() == GL_NO_ERROR, msg);
    glDeleteProgram(smooth);
    aglDestroyContext(ctx);
}

/* Way 12: what the display shows, not what the context draws into. */
static ULONG pixels_at(struct BitMap *bm)
{
    ULONG at = 0;
    APTR lock = LockBitMapTags(bm, LBMI_BASEADDRESS, (ULONG)&at, TAG_DONE);
    if (lock)
        UnLockBitMap(lock);
    return at;
}

/* Another buffer than the screen's own bitmap on display? By the pixels'
 * address: after a ChangeScreenBuffer the system may put the screen's
 * embedded BitMap, of the same pixels, in the place of the one it opened
 * with (when the screen goes behind another). */
static BOOL other_shown(struct Screen *s, struct BitMap *one)
{
    return s->ViewPort.RasInfo->BitMap != one && pixels_at(s->ViewPort.RasInfo->BitMap) != pixels_at(one);
}

static BOOL shown_is(struct Screen *s, int x, int y, int r, int g, int b)
{
    struct BitMap *bm = s->ViewPort.RasInfo->BitMap;
    struct RastPort rp;
    UBYTE px[4] = {0, 0, 0, 0};
    ULONG base = 0, bprow = 0, len;
    APTR lock = LockBitMapTags(bm, LBMI_BASEADDRESS, (ULONG)&base, LBMI_BYTESPERROW, (ULONG)&bprow, TAG_DONE);
    if (!lock) {
        printf("     the shown bitmap cannot be locked\n");
        return FALSE;
    }
    len = bprow * H;
    CachePostDMA((APTR)base, &len, 0); /* memory's bytes, as the display reads them */
    UnLockBitMap(lock);
    InitRastPort(&rp);
    rp.BitMap = bm;
    ReadPixelArray(px, 0, 0, 4, &rp, (UWORD)x, (UWORD)y, 1, 1, RECTFMT_RGBA);
    if (px[0] == r && px[1] == g && px[2] == b)
        return TRUE;
    printf("     shown (%d, %d) is %d %d %d, not %d %d %d\n", x, y, px[0], px[1], px[2], r, g, b);
    return FALSE;
}

/* 40 frames of one colour, each longer than a refresh: did the screen flip? */
static BOOL window_frames(int r, int g, int b, struct Screen *s, struct BitMap *one)
{
    BOOL moved = FALSE;
    int k;
    glClearColor(r, g, b, 1);
    for (k = 0; k < 40; k++) {
        glClear(GL_COLOR_BUFFER_BIT);
        aglSwapBuffers();
        Delay(2);
        moved |= other_shown(s, one);
    }
    Delay(25);
    return moved;
}

static void window_check(ULONG mode, const char *buffers)
{
    char old[16], m[128];
    LONG had = GetVar((STRPTR) "OGLES2/Buffers", (STRPTR)old, sizeof(old), GVF_GLOBAL_ONLY);
    struct Screen *s = OpenScreenTags(0, SA_DisplayID, mode, SA_Width, W, SA_Height, H, SA_Depth, 32, SA_Type,
                                      CUSTOMSCREEN, SA_Quiet, TRUE, SA_ShowTitle, FALSE, SA_Behind, TRUE, TAG_DONE);
    struct Window *full = s ? OpenWindowTags(0, WA_CustomScreen, (ULONG)s, WA_Left, 0, WA_Top, 0, WA_Width, W,
                                             WA_Height, H, WA_Borderless, TRUE, WA_Activate, FALSE, TAG_DONE) : 0;
    struct Window *win = OpenWindowTags(0, WA_Title, (ULONG) "m6_vsync", WA_InnerWidth, 320, WA_InnerHeight, 240,
                                        WA_DragBar, TRUE, WA_Activate, FALSE, TAG_DONE);
    struct BitMap *one = s ? s->ViewPort.RasInfo->BitMap : 0;
    BOOL moved, flips, ok;
    ULONG err = 0;
    UBYTE px[4] = {0, 0, 0, 0};
    void *ctx = 0;
    int k;
    if (full && win) {
        SetVar((STRPTR) "OGLES2/Buffers", (STRPTR)buffers, strlen(buffers), GVF_GLOBAL_ONLY);
        ctx = aglCreateContextTags2(&err, OGLES2_CCT_WINDOW, (ULONG)win, TAG_DONE);
        if (had >= 0)
            SetVar((STRPTR) "OGLES2/Buffers", (STRPTR)old, had, GVF_GLOBAL_ONLY);
        else
            DeleteVar((STRPTR) "OGLES2/Buffers", GVF_GLOBAL_ONLY);
    }
    sprintf(m, "window change, %s: a context in a window (error %lu)", buffers, (unsigned long)err);
    check(ctx != 0, m);
    if (ctx) {
        aglMakeCurrent(ctx);
        /* auto keeps one buffer on the Pi 3 */
        flips = strcmp(buffers, "auto") != 0 || auto_flips();
        window_frames(1, 0, 0, s, one);
        for (k = 0; k < 2; k++) {
            ScreenToFront(s);
            aglSetParamsTags2(OGLES2_CCT_WINDOW, (ULONG)full, TAG_DONE);
            glViewport(0, 0, W, H);
            moved = window_frames(0, 1, k, s, one);
            ok = shown_is(s, 5, 5, 0, 255, k * 255) && shown_is(s, W - 5, H - 5, 0, 255, k * 255);
            sprintf(m, "window change, %s: to the full screen (%d), shown, %s", buffers, k + 1,
                    moved ? "flipped" : "one buffer");
            check(ok && moved == flips && glGetError() == GL_NO_ERROR, m);
            ScreenToBack(s); /* Amiga+M, the program drawing all the while */
            window_frames(1, 0, 0, s, one);
            ScreenToFront(s);
            moved = window_frames(1, 1, k, s, one);
            ok = shown_is(s, 5, 5, 255, 255, k * 255) && shown_is(s, W - 5, H - 5, 255, 255, k * 255);
            sprintf(m, "window change, %s: the screen behind and in front again (%d), shown, %s", buffers, k + 1,
                    moved ? "flipped" : "one buffer");
            check(ok && moved == flips && glGetError() == GL_NO_ERROR, m);
            if (k)
                break; /* destroyed there */
            aglSetParamsTags2(OGLES2_CCT_WINDOW, (ULONG)win, TAG_DONE);
            ScreenToBack(s);
            glViewport(0, 0, 320, 240);
            moved = window_frames(0, 0, 1, s, one);
            ReadPixelArray(px, 0, 0, 4, win->RPort, (UWORD)(win->BorderLeft + 160), (UWORD)(win->BorderTop + 120), 1, 1,
                           RECTFMT_RGBA);
            sprintf(m, "window change, %s: back in the window (%d %d %d), the screen's own bitmap shown", buffers, px[0],
                    px[1], px[2]);
            check(!moved && px[0] == 0 && px[1] == 0 && px[2] == 255 && glGetError() == GL_NO_ERROR, m);
        }
        aglDestroyContext(ctx);
        sprintf(m, "window change, %s: the screen's own bitmap shown after the context", buffers);
        check(!other_shown(s, one), m);
        /* A context made in that window: each picture swapped, then a swap
         * with nothing drawn, which must leave it on display, also where
         * auto has just gone to three buffers. */
        ScreenToFront(s);
        SetVar((STRPTR) "OGLES2/Buffers", (STRPTR)buffers, strlen(buffers), GVF_GLOBAL_ONLY);
        ctx = aglCreateContextTags2(&err, OGLES2_CCT_WINDOW, (ULONG)full, TAG_DONE);
        if (had >= 0)
            SetVar((STRPTR) "OGLES2/Buffers", (STRPTR)old, had, GVF_GLOBAL_ONLY);
        else
            DeleteVar((STRPTR) "OGLES2/Buffers", GVF_GLOBAL_ONLY);
        if (ctx) {
            int bad = 0;
            aglMakeCurrent(ctx);
            glViewport(0, 0, W, H);
            for (k = 0, moved = FALSE; k < 40; k++) {
                glClearColor(k & 1, k >> 1 & 1, 1, 1);
                glClear(GL_COLOR_BUFFER_BIT);
                aglSwapBuffers();
                Delay(2);
                aglSwapBuffers();
                Delay(3);
                if (!shown_is(s, W / 2, H / 2, (k & 1) * 255, (k >> 1 & 1) * 255, 255)) {
                    printf("     (picture %d)\n", k + 1);
                    bad++;
                }
                moved |= other_shown(s, one);
            }
            sprintf(m, "empty swaps, %s: the picture stays (%d of 40 lost), %s", buffers, bad,
                    moved ? "flipped" : "one buffer");
            check(!bad && moved == flips, m);
            aglDestroyContext(ctx);
        } else
            check(FALSE, "empty swaps: a context in the full-screen window");
    }
    if (win)
        CloseWindow(win);
    if (full)
        CloseWindow(full);
    sprintf(m, "window change, %s: the screen closes", buffers);
    check(s && CloseScreen(s), m);
}

/* Way 12: a preserved colour, three buffers: every pixel read back right
 * after each swap, so from the copy the library has just made. */
static void readback_check(ULONG mode)
{
    void *ctx = open_ctx_tags(mode, FALSE, 3, OGLES2_SWAP_PRESERVED);
    UBYTE *px = malloc(W * H * 4);
    char m[96];
    long bad = 0, i;
    int k;
    if (!ctx || !px) {
        check(FALSE, "read back, preserved: the context and its memory");
        free(px);
        return;
    }
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    aglSwapBuffers();
    for (k = 0; k < 12; k++) {
        rect(0, k * 40, W, 40); /* from the top: k + 1 bands of white on red */
        aglSwapBuffers();
        memset(px, 0x55, W * H * 4);
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
        for (i = 0; i < (long)W * H; i++) {
            int white = H - 1 - i / W < (k + 1) * 40 ? 255 : 0;
            if (px[i * 4] != 255 || px[i * 4 + 1] != white || px[i * 4 + 2] != white)
                bad++;
        }
    }
    sprintf(m, "read back, preserved: 12 pictures right after their swaps (%ld pixels wrong)", bad);
    check(!bad && glGetError() == GL_NO_ERROR, m);
    free(px);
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
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR) "intuition.library", 39);
    if (!GfxBase || !CyberGfxBase || !IntuitionBase || !OGLES2Open() ||
        OpenDevice((STRPTR)TIMERNAME, UNIT_ECLOCK, &treq.tr_node, 0)) {
        printf("needs graphics and intuition 39, cybergraphics 41, timer.device and %s\n", OGLES2NAME);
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
    if (wanted(ways, "11")) {
        auto_check(mode);
        load_check(mode);
    }
    if (wanted(ways, "12")) {
        window_check(mode, "3");
        window_check(mode, "auto");
        readback_check(mode);
    }
    CloseDevice(&treq.tr_node);
    OGLES2Close();
    CloseLibrary(CyberGfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    CloseLibrary((struct Library *)GfxBase);
    printf("done\n");
    return fails ? 5 : 0;
}
