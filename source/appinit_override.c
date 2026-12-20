/* appinit_override.c -- replace libnx's weak __appInit.
 *
 * Ground truth (disassembled from libnx.a, not guessed): the default __appInit is
 *
 *   smInitialize -> hosversionGet -> appletInitialize -> hidInitialize
 *   -> timeInitialize -> __libnx_init_time -> fsInitialize -> fsdevMountSdmc
 *   -> __libnx_init_cwd          <-- crashes here on this firmware
 *   -> __nx_win_init             <-- viInitialize + window setup; console needs it
 *   -> userAppInit
 *
 * The crash is __libnx_init_cwd() -> chdir() -> svcBreak, so this version mirrors
 * the sequence exactly and simply omits that one step (our loader resolves its
 * own paths in nx_root_init and never relies on the process cwd).
 *
 * STAGE LOG: every step is written raw (open/write/fsync/close, no stdio) to
 * sdmc:/switch/astrodx2022/appinit.log as soon as the SD is mounted. A hang or
 * fault before consoleInit() leaves the screen black and produces no debug.log,
 * so this file is the only evidence of how far startup got. The first five
 * services run before the mount exists, so their Result codes are remembered
 * and logged together at the first opportunity.
 */
#include <switch.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

/* Internal libnx entry points (T symbols in libnx.a). */
extern void __nx_win_init(void);      /* returns Result in w0; not needed here */
extern void __libnx_init_time(void);

/* One line, raw, to both known install folders. Never allocates, never uses
 * stdio (stdout is not initialized this early), never returns an error. */
static void alog(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n > (int)sizeof buf - 2) n = (int)sizeof buf - 2;
    buf[n++] = '\n';
    static const char *paths[2] = {
        "sdmc:/switch/astrodx2022/appinit.log",
        "sdmc:/switch/astrodx/appinit.log",
    };
    for (unsigned i = 0; i < 2; i++) {
        int fd = open(paths[i], O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd < 0) continue;
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(fd, buf + off, (size_t)(n - off));
            if (w <= 0) break;
            off += w;
        }
        fsync(fd);
        close(fd);
    }
}

static void step(const char *what, Result rc)
{
    printf("appInit: %-22s rc=0x%x %s\n", what, (unsigned)rc,
           R_SUCCEEDED(rc) ? "ok" : "FAILED");
    consoleUpdate(NULL);
}

void __appInit(void)
{
    Result rc;
    Result r_sm, r_applet, r_hid, r_time, r_fs, r_mount;

    r_sm = smInitialize();
    if (hosversionGet() == 0) {
        if (R_SUCCEEDED(setsysInitialize())) {
            SetSysFirmwareVersion fw;
            if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw)))
                hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
            setsysExit();
        }
    }
    r_applet = appletInitialize();
    r_hid = hidInitialize();
    r_time = timeInitialize();
    __libnx_init_time();
    r_fs = fsInitialize();
    r_mount = fsdevMountSdmc();

    /* First point at which a file can be written. */
    alog("appInit: sm=0x%x applet=0x%x hid=0x%x time=0x%x fs=0x%x mount=0x%x",
         r_sm, r_applet, r_hid, r_time, r_fs, r_mount);

    /* __libnx_init_cwd() deliberately omitted. */

    alog("appInit: before __nx_win_init");
    __nx_win_init();            /* vi + window subsystem: console depends on it */
    alog("appInit: after __nx_win_init");

    consoleInit(NULL);
    printf("appInit: entered after full libnx init (no cwd)\n");
    consoleUpdate(NULL);

    step("smInitialize", r_sm);
    step("fsdevMountSdmc", r_mount);
    printf("appInit: done\n");
    consoleUpdate(NULL);
    alog("appInit: done (console up)");
}

/* Teardown must be the exact reverse of libnx's own __appExit (disassembled):
 *   __nx_win_exit -> fsdevUnmountAll -> fsExit -> timeExit -> hidExit
 *   -> appletExit -> smExit
 * Calling smExit before appletExit (the previous order here) leaves appletExit
 * talking to a dead sm session, which crashes on the way out. */
extern void __nx_win_exit(void);

void __appExit(void)
{
    __nx_win_exit();
    fsdevUnmountAll();
    fsExit();
    timeExit();
    hidExit();
    appletExit();
    smExit();
}
