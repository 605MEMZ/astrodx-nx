/* nx_exit.c -- terminate the way libnx itself does, minus the destructors.
 *
 * WHY THIS FILE EXISTS
 * --------------------
 * libnx's own exit is (nx/source/runtime/init.c):
 *
 *     void __libnx_exit(int rc)
 *     {
 *         __appExit();                              // tear down services
 *         __nx_exit(0, envGetExitFuncPtr());        // jump back into the LOADER
 *     }
 *
 * The second call matters: for an NRO, envGetExitFuncPtr() is the return
 * function hbl installed in the environment block. Calling it hands control
 * back to the homebrew loader, which then finishes the exit handshake and
 * returns to hbmenu. Calling svcExitProcess() instead kills the process behind
 * the loader's back; under title-override/application mode the system reports
 * that as "the software was closed because an error occurred".
 *
 * We cannot call __libnx_exit() directly because this loader maps seven Android
 * .so images whose C++ static destructors run in __libc_fini_array and fault.
 * So: run __appExit() ourselves (our override is the exact reverse of the init
 * order and touches only libnx services), then do the loader handshake.
 */
#include <switch.h>
#include <stdlib.h>
#include <switch/runtime/env.h>

#include "util.h"
#include "nx_exit.h"

void nx_exit_clean(int code)
{
  /* Declared here because libnx declares it internally to init.c only. */
  extern void __appExit(void);
  extern void __nx_exit(Result rc, LoaderReturnFn retaddr) __attribute__((noreturn));

  debugLogFlush();

  LoaderReturnFn ret = envGetExitFuncPtr();
  const char *want_td = getenv("ASTRODX_TEARDOWN");

  if (ret && !(want_td && want_td[0] == '1')) {
    /* Hand control straight back to hbl.
     *
     * Measured: with a valid return pointer, __appExit() never returns -- the
     * process dies inside the teardown and the console shows the system error
     * dialog. hbl terminates the process after the return function runs, so the
     * explicit service teardown is optional here; skipping it is what makes
     * "press A" go back to hbmenu quietly.
     * ASTRODX_TEARDOWN=1 restores the libnx order for diagnosis. */
    debugPrintf("[exit] loader return only (ret=%p), no teardown\n", (void *)ret);
    debugLogFlush();
    __nx_exit(0, ret);
  }

  debugPrintf("[exit] teardown path (ret=%p)\n", (void *)ret);
  debugLogFlush();
  __appExit();

  if (ret)
    __nx_exit(0, ret);          /* back into hbl: the clean path */

  /* No loader return function (should not happen under hbl): last resort. */
  debugPrintf("[exit] no loader return function -- svcExitProcess\n");
  debugLogFlush();
  svcExitProcess();
  for (;;) svcSleepThread(1000000000ULL);
}
