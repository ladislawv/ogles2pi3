/*
 * Page flipping on the Pi 4 card, timed against the display (plan 7.2,
 * "Page flipping revisited"): with VideoCore.card 2.0 two screen buffers
 * give 30 fps, a flip's messages coming two refreshes after the call. This
 * finds out where those refreshes go. A child process calls
 * ChangeScreenBuffer (it sleeps in it) while this task polls, without
 * sleeping, the HVS's status (SCALER_DISPSTAT1: the line it composes and
 * its frame count), the plane's pointer word in the display list (which
 * SetPanning writes), the word after it (the plane's context, written by
 * the HVS: where it reads now) and the two message ports. Each flip starts
 * at another line of the frame. For every flip it prints, as frames after
 * the call's (and the line), when the call returned, when the pointer word
 * changed (SetPanning), when the HVS read from the new buffer, and when
 * the safe and displayed messages came; then how often each count of
 * frames was seen.
 *   usage: m6_fliptime [FLIPS [MODE [b2b|lines [W H]]]]   (default 40 flips,
 * mode 0, the calls spread over the frame's lines, 640x480)
 * The display's own size (1920x1080) takes VideoCore.card's unscaled plane,
 * any other its scaled one.
 * MODE 1-3 also wraps VideoCore.card's hooks (the spy, below): 1 logs
 * them, 2 and 3 try a sooner flip.
 * Pi 4 (VC6) only: the display list at 0xF2404000, the HVS at 0xF2400000.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <exec/types.h>
#include <exec/ports.h>
#include <dos/dostags.h>
#include <dos/dosextens.h>
#include <devices/timer.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <proto/timer.h>

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;
struct Library *CyberGfxBase;
struct Device *TimerBase;
static struct timerequest treq;

static int W = 640, H = 480; /* arguments 4 and 5 */
#define DISPLIST ((volatile ULONG *)0xF2404000)
#define DISPLIST_WORDS 4096
#define DISPSTAT1 __builtin_bswap32(*(volatile ULONG *)0xF2400058) /* little-endian */
#define LE32(x) __builtin_bswap32(x)
#define LINE(s) ((s) & 0xfff)
#define FRAME(s) (((s) >> 12) & 0x3f)

static ULONG now_us(void)
{
    struct EClockVal ev;
    ULONG f = ReadEClock(&ev);
    return (ULONG)(((unsigned long long)ev.ev_hi << 32 | ev.ev_lo) * 1000000ULL / f);
}

/* ---- the spy (MODE 1-3): VideoCore.card 2.0's BoardInfo hooks wrapped ----
 * The BoardInfo is found from the card's base: vc4_VBlankInterrupt is
 * &bi->HardInterrupt. Offsets from the card's own headers (99455de, AmigaDev
 * gcc 16: VC4Base.vc4_VBlankInterrupt 296, DispSize 132; BoardInfo.CardBase
 * 52, HardInterrupt 68, SoftInterrupt 90, SetPanning 298, SetInterrupt 350,
 * DoubleBufferList 1554, WaitQ 1604). Wrapped: SetPanning, SetInterrupt
 * and rtg.library's soft interrupt (is_Code); each call logged with the
 * Pi's timer, the HVS's status, whether it runs on a task's stack or in an
 * interrupt, the double-buffer list and WaitQ. MODE 2 tries the fix that
 * went into VideoCore.card (dev/videocore-card/0001-*.patch, baa8a70):
 * when SetInterrupt(1) comes with a DBufInfo queued, nobody in WaitQ and
 * the HVS already reading the new buffer, rtg.library's soft interrupt is
 * caused at once (spy_int_before). Run 2026-12-05: the messages at the
 * first blank instead of the second. With the patched card, MODE 0 shows
 * the same. */
#define SYSTIMER_CLO (*(volatile ULONG *)0xF2003004)
#define BI_CARDBASE 52
#define BI_HARD 68
#define BI_SOFT 90
#define BI_SETPANNING 298
#define BI_SETINTERRUPT 350
#define BI_DBLIST 1554
#define BI_WAITQ 1604
#define VC_VBLANKINT 296
#define VC_DISPSIZE 132

struct spy_ev
{
    char type;       /* P SetPanning, p after it, I SetInterrupt, S soft interrupt, C caused by the spy */
    UBYTE in_int;    /* not on the running task's stack */
    UBYTE dblist;    /* the double-buffer list not empty */
    UBYTE waitq;     /* WaitQ not empty */
    ULONG stat, us, arg;
    ULONG task;      /* SysBase->ThisTask */
    UBYTE nq;        /* WaitQ's nodes */
    ULONG q[3];      /* its first node's words 2-4 */
};
#define SPY_MAX 512
static struct spy_ev spy_log[SPY_MAX];
static volatile int spy_n;
static UBYTE *spy_bi;
static int spy_mode;
static ULONG spy_height;
APTR orig_pan, orig_int, orig_soft;
volatile ULONG pan_addr, si_enable;

static BOOL spy_waitq(void)
{
    struct MinList *q = (struct MinList *)(spy_bi + BI_WAITQ);
    return !(q->mlh_Head == NULL || q->mlh_Head->mln_Succ == NULL);
}

static void spy_add(char type, ULONG arg)
{
    struct Task *t = SysBase->ThisTask;
    ULONG here = (ULONG)&t;
    int i;
    Disable();
    i = spy_n < SPY_MAX ? spy_n++ : -1;
    Enable();
    if (i < 0)
        return;
    spy_log[i].type = type;
    spy_log[i].in_int = !(t && here >= (ULONG)t->tc_SPLower && here <= (ULONG)t->tc_SPUpper);
    spy_log[i].dblist = *(APTR *)(spy_bi + BI_DBLIST) != NULL;
    spy_log[i].waitq = spy_waitq();
    spy_log[i].stat = DISPSTAT1;
    spy_log[i].us = LE32(SYSTIMER_CLO);
    spy_log[i].arg = arg;
    spy_log[i].task = (ULONG)t;
    /* WaitQ: its nodes counted, the first one's words after the MinNode
     * (what rtg.library keeps for a waiter). */
    {
        struct MinList *q = (struct MinList *)(spy_bi + BI_WAITQ);
        struct MinNode *n;
        int c = 0;
        spy_log[i].q[0] = spy_log[i].q[1] = spy_log[i].q[2] = 0;
        if (q->mlh_Head)
            for (n = q->mlh_Head; n->mln_Succ && c < 16; n = n->mln_Succ)
                if (c++ == 0) {
                    spy_log[i].q[0] = ((ULONG *)n)[2];
                    spy_log[i].q[1] = ((ULONG *)n)[3];
                    spy_log[i].q[2] = ((ULONG *)n)[4];
                }
        spy_log[i].nq = (UBYTE)c;
    }
}

void spy_pan_before(void)
{
    spy_add('P', pan_addr);
}

/* MODE 3: the task whose SetPanning last changed the pointer, and the line
 * after its write. */
static struct Task *spy_pan_task;
static ULONG spy_pan_line, spy_last_ptr;

void spy_pan_after(void)
{
    spy_add('p', pan_addr);
    if (pan_addr != spy_last_ptr) {
        spy_last_ptr = pan_addr;
        spy_pan_task = SysBase->ThisTask;
        spy_pan_line = LINE(DISPSTAT1);
    }
}

/* WaitQ holds one waiter, the task t (rtg.library's node: the MinNode, a
 * UWORD signal bit, the task: m6_fliptime mode 1, 2026-12-05). */
static BOOL spy_waitq_only(struct Task *t)
{
    struct MinList *q = (struct MinList *)(spy_bi + BI_WAITQ);
    struct MinNode *n = q->mlh_Head;
    if (!n || !n->mln_Succ || n->mln_Succ->mln_Succ)
        return FALSE; /* empty, or more than one */
    return *(UWORD *)((UBYTE *)n + 8) < 32 && *(struct Task **)((UBYTE *)n + 10) == t;
}

/* MODE 2's test: the HVS reads the buffer the plane points at (its
 * context word inside it). */
static ULONG spy_ptr_index, spy_bytes;
static BOOL spy_hvs_on_shown(void)
{
    ULONG p = LE32(DISPLIST[spy_ptr_index]) & 0x3fffffff, c = LE32(DISPLIST[spy_ptr_index + 1]) & 0x3fffffff;
    return c >= p && c < p + spy_bytes;
}

/* rtg.library's ChangeScreenBuffer (m6_fliptime mode 1, 2026-12-05):
 * SetPanning, a vblank's wait in WaitQ, then the DBufInfo on the list and
 * SetInterrupt(1); its messages at the next vblank. MODE 2: there, with the
 * HVS already on the new buffer and nobody in WaitQ, the soft interrupt now
 * (the messages one vblank sooner). */
void spy_int_before(void)
{
    spy_add('I', si_enable & 0xffff);
    /* MODE 3, REJECTED for the card (2026-12-06: ScrollVPort waits the
     * same way, so programs that flip by scrolling ran at 157 fps and drew
     * into the picture on display): ChangeScreenBuffer's wait ended at once,
     * when its SetPanning changed the pointer well inside a frame (taken at
     * the next one), it is WaitQ's only waiter and no flip is pending. Its
     * messages then come at the next blank (the DBufInfo queued now: MODE
     * 2's test fails, the HVS not yet on the new buffer), and rtg.library's
     * lock, held through the wait (LockBitMap of another buffer waited for
     * the call's end), goes at once. */
    if (spy_mode == 3 && (si_enable & 0xffff) && *(APTR *)(spy_bi + BI_DBLIST) == NULL &&
        spy_pan_task == SysBase->ThisTask && spy_pan_line >= 32 && spy_pan_line + 32 <= spy_height) {
        BOOL only;
        Disable();
        only = spy_waitq_only(SysBase->ThisTask);
        if (only) {
            spy_pan_task = NULL; /* once a pointer change */
            Cause((struct Interrupt *)(spy_bi + BI_SOFT));
        }
        Enable();
        spy_add('W', only);
    }
    if (spy_mode >= 2 && (si_enable & 0xffff) && *(APTR *)(spy_bi + BI_DBLIST) != NULL && !spy_waitq()) {
        if (spy_hvs_on_shown()) {
            spy_add('C', 1);
            Cause((struct Interrupt *)(spy_bi + BI_SOFT));
        } else {
            spy_add('C', 0); /* not yet: the normal way */
        }
    }
}

void spy_soft_before(void)
{
    spy_add('S', 0);
}

void spy_pan(void);
void spy_int(void);
void spy_soft(void);
asm("        .text\n"
    "        .even\n"
    "_spy_pan:\n"
    "        move.l  %a1,_pan_addr\n"
    "        movem.l %d0-%d2/%d7/%a0-%a1,-(%sp)\n"
    "        jsr     _spy_pan_before\n"
    "        movem.l (%sp)+,%d0-%d2/%d7/%a0-%a1\n"
    "        move.l  %a2,-(%sp)\n"
    "        move.l  _orig_pan,%a2\n"
    "        jsr     (%a2)\n"
    "        move.l  (%sp)+,%a2\n"
    "        movem.l %d0-%d1/%a0-%a1,-(%sp)\n"
    "        jsr     _spy_pan_after\n"
    "        movem.l (%sp)+,%d0-%d1/%a0-%a1\n"
    "        rts\n"
    "        .even\n"
    "_spy_int:\n"
    "        move.l  %d0,_si_enable\n"
    "        movem.l %d0-%d1/%a0-%a1,-(%sp)\n"
    "        jsr     _spy_int_before\n"
    "        movem.l (%sp)+,%d0-%d1/%a0-%a1\n"
    "        move.l  _orig_int,-(%sp)\n"
    "        rts\n"
    "        .even\n"
    "_spy_soft:\n"
    "        movem.l %d0-%d1/%a0-%a1/%a5-%a6,-(%sp)\n"
    "        jsr     _spy_soft_before\n"
    "        movem.l (%sp)+,%d0-%d1/%a0-%a1/%a5-%a6\n"
    "        move.l  _orig_soft,%a5\n"
    "        jmp     (%a5)\n");

/* The card's BoardInfo, or NULL with the reason printed. */
static UBYTE *spy_find(void)
{
    struct Library *vc;
    struct Interrupt *hard;
    UBYTE *bi;
    Forbid();
    vc = (struct Library *)FindName(&SysBase->LibList, (STRPTR) "VideoCore.card");
    Permit();
    if (!vc) {
        printf("spy: no VideoCore.card\n");
        return NULL;
    }
    hard = *(struct Interrupt **)((UBYTE *)vc + VC_VBLANKINT);
    if (!hard) {
        printf("spy: VideoCore.card without its vblank interrupt (not 2.0, or polling)\n");
        return NULL;
    }
    bi = (UBYTE *)hard - BI_HARD;
    if (*(APTR *)(bi + BI_CARDBASE) != (APTR)vc) {
        printf("spy: BoardInfo at 0x%08lx does not name the card (other offsets?)\n", (unsigned long)bi);
        return NULL;
    }
    spy_height = (ULONG)((UWORD *)((UBYTE *)vc + VC_DISPSIZE))[1];
    printf("spy: VideoCore.card at 0x%08lx, BoardInfo 0x%08lx, display %lu lines\n", (unsigned long)vc,
           (unsigned long)bi, (unsigned long)spy_height);
    return bi;
}

static void spy_on(void)
{
    Disable();
    orig_pan = *(APTR *)(spy_bi + BI_SETPANNING);
    orig_int = *(APTR *)(spy_bi + BI_SETINTERRUPT);
    orig_soft = ((struct Interrupt *)(spy_bi + BI_SOFT))->is_Code;
    *(APTR *)(spy_bi + BI_SETPANNING) = (APTR)spy_pan;
    *(APTR *)(spy_bi + BI_SETINTERRUPT) = (APTR)spy_int;
    ((struct Interrupt *)(spy_bi + BI_SOFT))->is_Code = (void (*)())spy_soft;
    Enable();
}

static void spy_off(void)
{
    Disable();
    *(APTR *)(spy_bi + BI_SETPANNING) = orig_pan;
    *(APTR *)(spy_bi + BI_SETINTERRUPT) = orig_int;
    ((struct Interrupt *)(spy_bi + BI_SOFT))->is_Code = (void (*)())orig_soft;
    Enable();
    Delay(10); /* a soft interrupt already caused runs out of our code first */
}

/* The log since `from`, times from t0 (the call). */
static void spy_print(int from, ULONG t0, ULONG call_frame)
{
    int i, n = spy_n;
    for (i = from; i < n; i++) {
        const struct spy_ev *e = &spy_log[i];
        printf("      %c %6ld us  frame +%lu line %4lu  %s%s%s arg %08lx  task %08lx", e->type, (long)(e->us - t0),
               (unsigned long)(((FRAME(e->stat) - call_frame) & 0x3f) >> 2), (unsigned long)LINE(e->stat),
               e->in_int ? "interrupt" : "task     ", e->dblist ? " dblist" : "       ",
               e->waitq ? " waitq" : "      ", (unsigned long)e->arg, (unsigned long)e->task);
        if (e->nq)
            printf("  WaitQ %u: %08lx %08lx %08lx", (unsigned)e->nq, (unsigned long)e->q[0], (unsigned long)e->q[1],
                   (unsigned long)e->q[2]);
        printf("\n");
    }
}

/* The child: CTRL_F flips sb_next on screen, CTRL_C ends it. */
static struct Screen *scr;
static struct ScreenBuffer *volatile sb_next;
static volatile int child_done, child_ok, child_end;
static struct Task *parent;

static void child_main(void)
{
    for (;;) {
        ULONG got = Wait(SIGBREAKF_CTRL_F | SIGBREAKF_CTRL_C);
        if (got & SIGBREAKF_CTRL_F) {
            child_ok = ChangeScreenBuffer(scr, sb_next) != 0;
            child_done = 1;
        }
        if (got & SIGBREAKF_CTRL_C)
            break;
    }
    Forbid();
    child_end = 1;
    Signal(parent, SIGBREAKF_CTRL_E);
}

/* One moment: the HVS's frame (6 bits) and line, and the time. */
struct when
{
    int seen;
    ULONG frame, line, us;
};

static void mark(struct when *w, ULONG s, ULONG us)
{
    if (!w->seen) {
        w->seen = 1;
        w->frame = FRAME(s);
        w->line = LINE(s);
        w->us = us;
    }
}

/* Frames from the call's to w's: the field steps by 4 a refresh on the
 * station (m6_fliptime's first run), so it wraps at 16 frames. */
static int frames_after(const struct when *call, const struct when *w)
{
    return w->seen ? (int)(((w->frame - call->frame) & 0x3f) >> 2) : -1;
}

#define EVENTS 5
static const char *const ev_name[EVENTS] = {"call returned", "pointer word written", "HVS reads the new buffer",
                                            "safe message", "displayed message"};

int main(int argc, char **argv)
{
    int flips = argc > 1 && atoi(argv[1]) > 0 ? atoi(argv[1]) : 40;
    int spy_flips = 8; /* flips whose spy log is printed */
    int b2b;
    struct ScreenBuffer *sb[2] = {0, 0};
    struct MsgPort *safe_port = 0, *disp_port = 0;
    struct Process *child = 0;
    ULONG mode, err = 0, base[2] = {0, 0}, bprow = 0, ptr_index = 0, lines_max = 0, lock_sum = 0, lock_max = 0;
    int i, k, cur = 1, hist[EVENTS][8];
    int rc = 5;
    memset(hist, 0, sizeof(hist));
    spy_mode = argc > 2 ? atoi(argv[2]) : 0;
    b2b = argc > 3 && !strcmp(argv[3], "b2b");
    if (argc > 5 && atoi(argv[4]) > 0 && atoi(argv[5]) > 0) {
        W = atoi(argv[4]);
        H = atoi(argv[5]);
    }
    if (spy_mode < 0 || spy_mode > 3)
        spy_mode = 0;
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR) "intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary((STRPTR) "graphics.library", 39);
    CyberGfxBase = OpenLibrary((STRPTR) "cybergraphics.library", 41);
    if (!IntuitionBase || !GfxBase || !CyberGfxBase || OpenDevice((STRPTR)TIMERNAME, UNIT_ECLOCK, &treq.tr_node, 0)) {
        printf("needs intuition and graphics 39, cybergraphics 41, timer.device\n");
        return 20;
    }
    TimerBase = treq.tr_node.io_Device;
    mode = BestCModeIDTags(CYBRBIDTG_NominalWidth, W, CYBRBIDTG_NominalHeight, H, CYBRBIDTG_Depth, 32, TAG_DONE);
    if (mode != (ULONG)INVALID_ID)
        scr = OpenScreenTags(0, SA_Depth, 24, SA_DisplayID, mode, SA_Width, W, SA_Height, H, SA_ErrorCode,
                             (ULONG)&err, SA_ShowTitle, FALSE, SA_Draggable, FALSE, SA_Quiet, TRUE, TAG_DONE);
    if (!scr) {
        printf("FAIL: no %dx%d 32-bit screen (mode 0x%08lx, error %lu)\n", W, H, (unsigned long)mode,
               (unsigned long)err);
        return 20;
    }
    safe_port = CreateMsgPort();
    disp_port = CreateMsgPort();
    sb[0] = AllocScreenBuffer(scr, 0, SB_SCREEN_BITMAP);
    sb[1] = AllocScreenBuffer(scr, 0, SB_COPY_BITMAP);
    if (!safe_port || !disp_port || !sb[0] || !sb[1]) {
        printf("FAIL: no screen buffers\n");
        goto out;
    }
    for (i = 0; i < 2; i++) {
        APTR lock;
        sb[i]->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort = safe_port;
        sb[i]->sb_DBufInfo->dbi_DispMessage.mn_ReplyPort = disp_port;
        lock = LockBitMapTags(sb[i]->sb_BitMap, LBMI_BASEADDRESS, (ULONG)&base[i], LBMI_BYTESPERROW, (ULONG)&bprow,
                              TAG_DONE);
        if (lock)
            UnLockBitMap(lock);
    }
    printf("%dx%d, buffers at 0x%08lx and 0x%08lx, %lu bytes a row\n", W, H, (unsigned long)base[0], (unsigned long)base[1],
           (unsigned long)bprow);
    /* The plane's pointer word: 0xC0000000 | the shown buffer's address. */
    for (i = 0; i < DISPLIST_WORDS; i++)
        if ((LE32(DISPLIST[i]) & 0x3fffffff) == (base[0] & 0x3fffffff)) {
            ptr_index = (ULONG)i;
            break;
        }
    if (i == DISPLIST_WORDS) {
        printf("FAIL: no display-list word points at buffer 1 (not the Pi 4, or panned)\n");
        goto out;
    }
    printf("the plane's pointer word: display list word %lu = 0x%08lx, the context after it 0x%08lx\n",
           (unsigned long)ptr_index, (unsigned long)LE32(DISPLIST[ptr_index]),
           (unsigned long)LE32(DISPLIST[ptr_index + 1]));
    /* The frame's last line, from a frame's worth of reads. */
    {
        ULONG t0 = now_us();
        while (now_us() - t0 < 40000) {
            ULONG l = LINE(DISPSTAT1);
            if (l > lines_max)
                lines_max = l;
        }
    }
    printf("the HVS's line counts to %lu\n", (unsigned long)lines_max);
    parent = FindTask(0);
    SetSignal(0, SIGBREAKF_CTRL_E | SIGBREAKF_CTRL_F);
    child = CreateNewProcTags(NP_Entry, (ULONG)child_main, NP_Name, (ULONG) "m6_fliptime flips", NP_Priority,
                              (ULONG)(LONG)(parent->tc_Node.ln_Pri + 1), TAG_DONE);
    if (!child) {
        printf("FAIL: no child process\n");
        goto out;
    }
    if (spy_mode) {
        spy_ptr_index = ptr_index;
        spy_bytes = bprow * H;
        spy_bi = spy_find();
        if (!spy_bi)
            goto stop;
        spy_on();
        printf("spy on, mode %d%s\n", spy_mode,
               spy_mode == 2 ? ": the soft interrupt caused when the DBufInfo is queued and the HVS is on the new "
                               "buffer"
                             : "");
    }
    printf("flip  call at line  | frames after the call's (line): returned, pointer written, HVS reads it, safe, "
           "displayed\n");
    for (k = 0; k < flips; k++) {
        struct when call, ev[EVENTS];
        ULONG target = (ULONG)k * (lines_max + 1) / (ULONG)flips, s, t0, newlo, newhi;
        int got_safe = 0, got_disp = 0;
        int spy_from, lock_in_call;
        ULONG t_sys, call_stat, lock_us;
        APTR lock;
        memset(&call, 0, sizeof(call));
        memset(ev, 0, sizeof(ev));
        /* Where the buffer is now: rtg.library moves a bitmap into the
         * card's memory to show it (buffer 2 from fast RAM, first run). */
        lock = LockBitMapTags(sb[cur]->sb_BitMap, LBMI_BASEADDRESS, (ULONG)&base[cur], TAG_DONE);
        if (lock)
            UnLockBitMap(lock);
        newlo = base[cur] & 0x3fffffff;
        newhi = newlo + bprow * H;
        /* The call at line `target` (a frame at most); argument 3 "b2b":
         * at once, right after the last flip's messages (m6_flip way 3). */
        t0 = now_us();
        while (!b2b && LINE(DISPSTAT1) != target && now_us() - t0 < 20000)
            ;
        spy_from = spy_n;
        t_sys = LE32(SYSTIMER_CLO);
        s = call_stat = DISPSTAT1;
        mark(&call, s, now_us());
        child_done = 0;
        sb_next = sb[cur];
        Signal(&child->pr_Task, SIGBREAKF_CTRL_F);
        /* The child (a priority above) is in ChangeScreenBuffer now, asleep
         * till the blank: how long a LockBitMap of the other buffer takes
         * meanwhile (ogles2's locks took 5.6 ms on average in Doom 3 with
         * the flips on a task of their own). */
        {
            ULONG l0 = LE32(SYSTIMER_CLO), b2 = 0;
            APTR lk;
            while (LE32(SYSTIMER_CLO) - l0 < 500)
                ;
            l0 = LE32(SYSTIMER_CLO);
            lk = LockBitMapTags(sb[cur ^ 1]->sb_BitMap, LBMI_BASEADDRESS, (ULONG)&b2, TAG_DONE);
            lock_us = LE32(SYSTIMER_CLO) - l0;
            lock_in_call = !child_done;
            if (lk)
                UnLockBitMap(lk);
        }
        t0 = now_us();
        while (now_us() - t0 < 200000 && !(child_done && got_safe && got_disp && ev[1].seen && ev[2].seen)) {
            ULONG p, c;
            s = DISPSTAT1;
            p = LE32(DISPLIST[ptr_index]) & 0x3fffffff;
            c = LE32(DISPLIST[ptr_index + 1]) & 0x3fffffff;
            if (child_done)
                mark(&ev[0], s, now_us());
            if (p == newlo)
                mark(&ev[1], s, now_us());
            if (c >= newlo && c < newhi)
                mark(&ev[2], s, now_us());
            /* The status read again once a message is there: this task may
             * have waited between the read above and GetMsg (the child, the
             * soft interrupt), so `s` can be from before the blank. */
            if (!got_safe && GetMsg(safe_port)) {
                got_safe = 1;
                mark(&ev[3], DISPSTAT1, now_us());
            }
            if (!got_disp && GetMsg(disp_port)) {
                got_disp = 1;
                mark(&ev[4], DISPSTAT1, now_us());
            }
        }
        if (child_done)
            mark(&ev[0], DISPSTAT1, now_us()); /* done after the loop's last look */
        printf("%3d   %4lu", k, (unsigned long)call.line);
        for (i = 0; i < EVENTS; i++) {
            int f = frames_after(&call, &ev[i]);
            if (f < 0)
                printf("  never  ");
            else
                printf("  %d (%4lu)", f, (unsigned long)ev[i].line);
            if (f >= 0)
                hist[i][f < 7 ? f : 7]++;
        }
        printf("  lock %5lu us%s%s\n", (unsigned long)lock_us, lock_in_call ? "" : " (call over)",
               child_ok ? "" : "  REFUSED");
        lock_sum += lock_us;
        if (lock_us > lock_max)
            lock_max = lock_us;
        if (spy_bi && k < spy_flips)
            spy_print(spy_from, t_sys, FRAME(call_stat));
        if (!child_done || !got_safe || !got_disp) {
            printf("FAIL: flip %d not finished in 200 ms\n", k);
            goto stop;
        }
        cur ^= 1;
    }
    printf("LockBitMap of the other buffer during the call: %lu us on average, %lu at most\n",
           (unsigned long)(lock_sum / (ULONG)flips), (unsigned long)lock_max);
    for (i = 0; i < EVENTS; i++) {
        int f;
        printf("%-26s", ev_name[i]);
        for (f = 0; f < 8; f++)
            if (hist[i][f])
                printf("  %d frame%s after: %d", f, f == 1 ? "" : "s", hist[i][f]);
        printf("\n");
    }
    rc = 0;
stop:
    Signal(&child->pr_Task, SIGBREAKF_CTRL_C);
    while (!child_end)
        Wait(SIGBREAKF_CTRL_E);
out:
    /* The screen's own bitmap shown again before the buffers go. */
    if (sb[0] && sb[1] && cur == 0 && ChangeScreenBuffer(scr, sb[0])) {
        Delay(5);
        while (GetMsg(safe_port) || GetMsg(disp_port))
            ;
    }
    Delay(5);
    while (safe_port && GetMsg(safe_port))
        ;
    while (disp_port && GetMsg(disp_port))
        ;
    if (spy_bi) {
        spy_off();
        printf("spy off (%d calls logged)\n", spy_n);
    }
    if (sb[1])
        FreeScreenBuffer(scr, sb[1]);
    if (sb[0])
        FreeScreenBuffer(scr, sb[0]);
    if (safe_port)
        DeleteMsgPort(safe_port);
    if (disp_port)
        DeleteMsgPort(disp_port);
    CloseScreen(scr);
    CloseDevice(&treq.tr_node);
    printf("done\n");
    return rc;
}
