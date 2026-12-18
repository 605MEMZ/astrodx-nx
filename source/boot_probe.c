/* boot_probe.c -- path-resolution-free boot breadcrumbs.
 *
 * The loader's own logger writes to nx_rp("/debug.log"), which depends on
 * nx_root_init() having resolved the NRO's folder from argv[0]. When that
 * resolution fails the path is invalid and every write is dropped silently,
 * so a hang before the first successful open leaves no evidence anywhere.
 *
 * This probe writes to a hardcoded absolute path, opens/appends/closes per
 * line, and fsyncs, so it survives a hang or a hard fault. It never allocates
 * and never depends on any loader state.
 */
#include <switch.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

/* The install folder is NOT guaranteed to be sdmc:/switch/astrodx: the card this
 * build is deployed to uses sdmc:/switch/astrodx2022, and a hardcoded path there
 * silently produced no breadcrumbs at all for days. Try both, in order. */
static const char *probe_paths[2][2] = {
    { "sdmc:/switch/astrodx2022/premain.log", "sdmc:/switch/astrodx/premain.log" },
    { "sdmc:/switch/astrodx2022/preinit.log", "sdmc:/switch/astrodx/preinit.log" },
};

/* Which of the two folders actually accepts writes; -1 = not probed yet. */
static int probe_dir = -1;

static int probe_open(int which)
{
    if (probe_dir >= 0) {
        int fd = open(probe_paths[which][probe_dir], O_WRONLY | O_CREAT | O_APPEND, 0777);
        if (fd >= 0) return fd;
    }
    for (int d = 0; d < 2; d++) {
        int fd = open(probe_paths[which][d], O_WRONLY | O_CREAT | O_APPEND, 0777);
        if (fd >= 0) { probe_dir = d; return fd; }
    }
    return -1;
}

/* Runs from .init_array, i.e. BEFORE main() and before any console init. A
 * raw write, no stdio: if this line never appears, the process died during
 * loading/relocation or inside libnx init, not in our own code. */
__attribute__((constructor(101))) static void early_marker(void)
{
    int fd = probe_open(0);
    if (fd < 0) return;
    const char *m = "constructor reached (pre-main)\n";
    write(fd, m, strlen(m));
    fsync(fd);
    close(fd);
}


static void probe_write(const char *msg)
{
    int fd = probe_open(0);
    if (fd < 0) return;
    write(fd, msg, strlen(msg));
    write(fd, "\n", 1);
    fsync(fd);
    close(fd);
}

void boot_probe(const char *msg)
{
    probe_write(msg);
}

void boot_probe_fmt(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    boot_probe(buf);
}

/* Runs from .preinit_array: before EVERY constructor, immediately after libnx
 * finishes crt0 init. If premain.log appears but preinit.log does not, the hang
 * is in libnx init or relocation; if both appear, it is inside a C++ ctor. */
static void preinit_marker(void)
{
    int fd = probe_open(1);
    if (fd < 0) return;
    const char *m = "preinit reached (before any constructor)\n";
    write(fd, m, strlen(m));
    fsync(fd);
    close(fd);
}
__attribute__((section(".preinit_array"), used))
static void (*const nx_preinit_entry)(void) = preinit_marker;