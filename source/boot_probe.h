#ifndef BOOT_PROBE_H
#define BOOT_PROBE_H

/* Path-resolution-free breadcrumbs: always sdmc:/switch/astrodx/boot.log. */
void boot_probe(const char *msg);
void boot_probe_fmt(const char *fmt, ...);

#endif
