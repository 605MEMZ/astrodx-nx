#ifndef NX_EXIT_H
#define NX_EXIT_H

/* Terminate the process the way libnx does: tear down services, then hand
 * control back to the loader that started this NRO (see nx_exit.c).
 * Never returns. */
void nx_exit_clean(int code) __attribute__((noreturn));

#endif /* NX_EXIT_H */
