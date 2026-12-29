/* main.c — « POM68K Disques », the guest-side agent (docs/SCSI_HOTPLUG.md § 3).
 *
 * A small application that polls the emulator twice a second through the
 * vendor SCSI command $C0 on target 0 (src/ScsiAgentMailbox.h), performs a
 * mount or unmount with the File Manager (mount.c) and answers with $C1.
 * Every poll is the emulator's heartbeat for « agent present ». Quitting
 * unmounts the volumes served by our driver first: the driver's code
 * lives in this application.
 *
 * The application stays in Startup Items when the disk moves to another
 * emulator or to a real Macintosh, where nothing answers $C0. So it shows no
 * window and installs no driver before the first answer, and quits after
 * kGiveUpPolls polls without one. */
#include <MacTypes.h>
#include <Quickdraw.h>
#include <Fonts.h>
#include <Windows.h>
#include <Menus.h>
#include <TextEdit.h>
#include <Dialogs.h>
#include <Events.h>
#include <AppleEvents.h>
#include <OSUtils.h>
#include <Errors.h>
#include <string.h>
#include <stdio.h>

#include "drv.h"
#include "glue.h"
#include "mount.h"


#define kPollTicks 30
#define kGiveUpPolls 10     /* five seconds: not running on POM68K */
#define kPayload   64

static WindowPtr         gWindow;
static AgentDriverState *gDriver;
static char              gLine1[80] = "POM68K Disks - mount agent";
static char              gLine2[80] = "waiting for the driver";
static char              gLine3[80] = "";
static unsigned long     gPolls, gErrors;
static OSErr             gDriverErr;

static void redraw(void)
{
    Rect r = gWindow->portRect;
    SetPort(gWindow);
    EraseRect(&r);
    MoveTo(10, 20); DrawText(gLine1, 0, (short)strlen(gLine1));
    MoveTo(10, 40); DrawText(gLine2, 0, (short)strlen(gLine2));
    MoveTo(10, 60); DrawText(gLine3, 0, (short)strlen(gLine3));
}

static void setLine(char *line, const char *text)
{
    strncpy(line, text, 79);
    line[79] = 0;
    redraw();
}

/* The first answer: this is POM68K. The driver, then the window. */
static void start(void)
{
    char msg[80];
    gDriverErr = agentDriverInstall(&gDriver);
    if (gDriverErr != noErr)
        sprintf(msg, "driver refused: error %d, TIB %d bytes", gDriverErr, (int)sizeof(SCSIInstr));
    else
        sprintf(msg, "driver .POM68KHD ready (one SCSI unit per mounted target)");
    ShowWindow(gWindow);
    setLine(gLine2, msg);
}

/* One poll: ask, act, answer. */
static void poll(void)
{
    unsigned char buf[kPayload];
    unsigned char cdb[6] = { 0xC0, 0, 0, 0, kPayload, 0 };
    unsigned char kind, id, seq;
    short         drive = 0;
    unsigned char volName[28];
    OSErr         e;
    char          msg[80];

    memset(buf, 0, sizeof buf);
    e = agentScsiTransfer(0, cdb, 6, (Ptr)buf, kPayload, false, 0, 0);
    if (e != noErr || memcmp(buf, "POMA", 4) != 0) {
        gErrors++;
        if (!gPolls) return;                /* nobody has answered yet: silent */
        sprintf(msg, "poll: error %d (%lu)", e, gErrors);
        setLine(gLine3, msg);
        return;
    }
    if (!gPolls++) start();
    kind = buf[5]; id = buf[6]; seq = buf[7];
    if (kind == 0) {
        if ((gPolls & 7) == 0) {
            sprintf(msg, "polls: %lu", gPolls);
            setLine(gLine3, msg);
        }
        return;
    }
    volName[0] = 0;
    if (!gDriver) e = gDriverErr ? gDriverErr : unitEmptyErr;   /* no driver: say so */
    else if (kind == 1) e = agentMount(gDriver, (short)id, &drive, volName);
    else if (kind == 2) e = agentUnmount(gDriver, (short)id);
    else e = paramErr;

    memset(buf, 0, sizeof buf);
    memcpy(buf, "POMR", 4);
    buf[4] = 1; buf[5] = kind; buf[6] = id; buf[7] = seq;
    buf[8] = (unsigned char)(((unsigned short)e) >> 8); buf[9] = (unsigned char)e;
    buf[10] = (unsigned char)(((unsigned short)drive) >> 8); buf[11] = (unsigned char)drive;
    if (e == noErr && kind == 1) {
        memcpy(buf + 12, volName, (size_t)volName[0] + 1);
    } else if (e == noErr) {
        memcpy(buf + 12, "\punmounted", 10);
    } else {
        sprintf(msg, "error %d", e);
        buf[12] = (unsigned char)strlen(msg);
        memcpy(buf + 13, msg, buf[12]);
    }
    cdb[0] = 0xC1;
    agentScsiTransfer(0, cdb, 6, (Ptr)buf, kPayload, true, 0, 0);

    sprintf(msg, "%s SCSI %d: %s %.*s", kind == 1 ? "mount" : "unmount", id,
            e == noErr ? "ok" : "error", (int)buf[12], (const char *)buf + 13);
    setLine(gLine2, msg);
}

int main(void)
{
    Rect          bounds = { 60, 40, 140, 420 };
    EventRecord   ev;
    unsigned long nextPoll = TickCount();
    Boolean       running = true;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    gWindow = NewWindow(NULL, &bounds, "\pPOM68K Disks", false, noGrowDocProc,
                        (WindowPtr)-1, true, 0);
    SetPort(gWindow);

    while (running) {
        if (gDriver) gDriver->heartbeat++;
        /* Not diskMask: the disk-inserted event PBMountVol posts is the
         * Finder's to consume (it learns of the new volume from it); the
         * front application swallowing it left the Finder with a volume it
         * never heard of — « There is a problem with the disk » (2026-09-14). */
        if (WaitNextEvent(everyEvent & ~diskMask, &ev, kPollTicks / 2, NULL)) {
            switch (ev.what) {
                case keyDown:
                    if ((ev.modifiers & cmdKey) && (ev.message & charCodeMask) == 'q')
                        running = false;
                    break;
                case mouseDown: {
                    WindowPtr w;
                    short part = FindWindow(ev.where, &w);
                    if (part == inGoAway && w == gWindow &&
                        TrackGoAway(w, ev.where)) running = false;
                    else if (part == inDrag && w == gWindow)
                        DragWindow(w, ev.where, &qd.screenBits.bounds);
                    break;
                }
                case updateEvt:
                    BeginUpdate(gWindow);
                    redraw();
                    EndUpdate(gWindow);
                    break;
                case kHighLevelEvent:
                    AEProcessAppleEvent(&ev);    /* replies to our own sends */
                    break;
                default:
                    break;
            }
        }
        if (TickCount() >= nextPoll) {
            nextPoll = TickCount() + kPollTicks;
            poll();
            if (!gPolls && gErrors >= kGiveUpPolls) running = false;
        }
    }
    if (gDriver) {
        agentUnmountAll(gDriver);
        agentDriverRemove(gDriver);
    }
    return 0;
}
