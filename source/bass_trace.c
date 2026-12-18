/* BASS API tracing wrappers.
 *
 * The game's audio system initialises BEFORE the splash screen
 * (RuntimeInitializeOnLoads.json: AstroDX.Audio.AudioSystem.Initialize, loadTypes
 * 3), the mixer runs but every sample is silence (peak=0), and a managed
 * NullReferenceException follows the moment the first frame is up. That is
 * consistent with a BASS call returning 0 and the managed wrapper dereferencing
 * the result -- but nothing in the log says which call failed.
 *
 * These wrappers sit between the managed P/Invoke and the real libbass/libbassmix
 * code, print the arguments and the return value, and then tail into the real
 * implementation so behaviour is unchanged. dlsym_fake() substitutes them for the
 * handful of names below and leaves every other export untouched.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

extern int debugPrintf(char *fmt, ...);
/* dlsym_fake() backing: searches the loaded .so modules' exports by name. */
extern void *so_resolve_external(const char *name);

typedef int       (*fn_init)(int, uint32_t, uint32_t, void *, void *);
typedef void      (*fn_free)(void);
typedef void     *(*fn_pluginload)(const char *, uint32_t);
typedef uint32_t  (*fn_streamcreatefile)(int, const void *, uint64_t, uint64_t, uint32_t);
typedef uint32_t  (*fn_streamcreate)(uint32_t, uint32_t, uint32_t, uint32_t, void *, void *);
typedef int       (*fn_channelplay)(uint32_t, int);
typedef int       (*fn_channelpause)(uint32_t);
typedef int       (*fn_errorgetcode)(void);
typedef int       (*fn_channelsetattribute)(uint32_t, uint32_t, float);
typedef int       (*fn_mixerstreamcreate)(uint32_t, uint32_t, uint32_t, void *);

static struct {
  fn_init               init;
  fn_free               bfree;
  fn_pluginload         pluginload;
  fn_streamcreatefile   streamcreatefile;
  fn_streamcreate       streamcreate;
  fn_channelplay        channelplay;
  fn_channelpause       channelpause;
  fn_errorgetcode       errorgetcode;
  fn_channelsetattribute channelsetattribute;
  fn_mixerstreamcreate  mixerstreamcreate;
  void                 *real[10];
} B;

/* Managed code can reach a wrapper before dlsym_fake() has ever seen the
 * symbol it tails into, leaving the cached pointer NULL (e.g. it calls
 * BASS_PluginLoadW without ever dlsym()ing BASS_PluginLoad or
 * BASS_ErrorGetCode). Resolve those straight from the loaded modules on use. */
static void ensure_errorgetcode(void) {
  if (!B.errorgetcode)
    B.errorgetcode = (fn_errorgetcode)so_resolve_external("BASS_ErrorGetCode");
}

static int   w_init(int dev, uint32_t freq, uint32_t flags, void *win, void *clsid) {
  int r = B.init ? B.init(dev, freq, flags, win, clsid) : -1;
  debugPrintf("[bass] BASS_Init(dev=%d, freq=%u, flags=0x%x) -> %d%s\n",
              dev, freq, flags, r, r ? "" : "  *** FAILED ***");
  if (!r) {
    ensure_errorgetcode();
    debugPrintf("[bass]   error=%d\n", B.errorgetcode ? B.errorgetcode() : -999);
  }
  return r;
}
static void  w_free(void) { debugPrintf("[bass] BASS_Free()\n"); if (B.bfree) B.bfree(); }
static void *w_pluginload(const char *file, uint32_t flags) {
  if (!B.pluginload)
    B.pluginload = (fn_pluginload)so_resolve_external("BASS_PluginLoad");
  void *h = B.pluginload ? B.pluginload(file, flags) : NULL;
  debugPrintf("[bass] BASS_PluginLoad(%s,0x%x) -> %p%s\n",
              file ? file : "(null)", flags, h, h ? "" : "  *** FAILED ***");
  return h;
}
static uint32_t w_streamcreatefile(int mem, const void *file, uint64_t off, uint64_t len, uint32_t flags) {
  uint32_t h = B.streamcreatefile ? B.streamcreatefile(mem, file, off, len, flags) : 0;
  debugPrintf("[bass] BASS_StreamCreateFile(mem=%d,file=%s,off=%llu,len=%llu,flags=0x%x) -> 0x%x%s\n",
              mem, (file && !mem) ? (const char *)file : "(mem)",
              (unsigned long long)off, (unsigned long long)len, flags, h,
              h ? "" : "  *** FAILED ***");
  if (!h) {
    ensure_errorgetcode();
    debugPrintf("[bass]   error=%d\n", B.errorgetcode ? B.errorgetcode() : -999);
  }
  return h;
}
static uint32_t w_streamcreate(uint32_t freq, uint32_t chans, uint32_t flags, uint32_t proc, void *user, void *sync) {
  uint32_t h = B.streamcreate ? B.streamcreate(freq, chans, flags, proc, user, sync) : 0;
  debugPrintf("[bass] BASS_StreamCreate(freq=%u,ch=%u,flags=0x%x) -> 0x%x%s\n",
              freq, chans, flags, h, h ? "" : "  *** FAILED ***");
  return h;
}
static int   w_channelplay(uint32_t h, int restart) {
  int r = B.channelplay ? B.channelplay(h, restart) : 0;
  debugPrintf("[bass] BASS_ChannelPlay(0x%x,%d) -> %d%s\n", h, restart, r, r ? "" : "  *** FAILED ***");
  return r;
}
static int   w_channelpause(uint32_t h) {
  int r = B.channelpause ? B.channelpause(h) : 0;
  debugPrintf("[bass] BASS_ChannelPause(0x%x) -> %d\n", h, r);
  return r;
}
static int   w_channelsetattribute(uint32_t h, uint32_t attrib, float v) {
  int r = B.channelsetattribute ? B.channelsetattribute(h, attrib, v) : 0;
  debugPrintf("[bass] BASS_ChannelSetAttribute(0x%x,attrib=%u,%.3f) -> %d%s\n",
              h, attrib, (double)v, r, r ? "" : "  *** FAILED ***");
  return r;
}
static uint32_t w_mixerstreamcreate(uint32_t freq, uint32_t chans, uint32_t flags, void *win) {
  uint32_t h = B.mixerstreamcreate ? B.mixerstreamcreate(freq, chans, flags, win) : 0;
  debugPrintf("[bass] BASS_Mixer_StreamCreate(freq=%u,ch=%u,flags=0x%x) -> 0x%x%s\n",
              freq, chans, flags, h, h ? "" : "  *** FAILED ***");
  return h;
}

/* BASS_PluginLoadW -- the managed side asks for the WIDE entry point first and
 * falls back to the ANSI one when dlsym fails (the log shows
 * "dlsym(BASS_PluginLoadW) -> NULL" right before the load). BASS on Android only
 * ships the ANSI symbol, so the fallback then receives a UTF-16 buffer and reads
 * it as ANSI -- the trace shows the plugin "b", i.e. "bassopus" truncated at the
 * first NUL. Provide the wide entry point by converting to UTF-8 ourselves. */
static void *w_pluginloadw(const uint16_t *w, uint32_t flags) {
  char path[768];
  if (!w) return NULL;
  size_t i = 0;
  for (; i + 1 < sizeof path && w[i]; i++) path[i] = (char)(w[i] < 0x80 ? w[i] : '?');
  path[i] = 0;
  debugPrintf("[bass] BASS_PluginLoadW(%s,0x%x)\n", path, flags);
  /* Phase 2: we already converted the string to UTF-8, so the ANSI loader must
   * NOT be told the pointer is UTF-16 -- BASS_UNICODE (0x80000000) left set
   * made bassopus/bassflac reads the UTF-8 bytes as wide chars and fail. */
  void *h = w_pluginload(path, flags & ~0x80000000u);
  if (!h) {
    ensure_errorgetcode();
    debugPrintf("[bass]   PluginLoadW error=%d\n",
                B.errorgetcode ? B.errorgetcode() : -999);
  }
  return h;
}

/* Returns a tracing wrapper for the symbols above, or NULL to leave the caller's
 * real pointer alone. */
void *nx_bass_wrap(const char *name, void *real) {
  if (!name || !real) return NULL;
  if (!strcmp(name, "BASS_Init"))                  { B.init = (fn_init)real; return (void *)&w_init; }
  if (!strcmp(name, "BASS_Free"))                  { B.bfree = (fn_free)real; return (void *)&w_free; }
  if (!strcmp(name, "BASS_PluginLoad"))            { B.pluginload = (fn_pluginload)real; return (void *)&w_pluginload; }
  if (!strcmp(name, "BASS_StreamCreateFile"))      { B.streamcreatefile = (fn_streamcreatefile)real; return (void *)&w_streamcreatefile; }
  if (!strcmp(name, "BASS_StreamCreate"))          { B.streamcreate = (fn_streamcreate)real; return (void *)&w_streamcreate; }
  if (!strcmp(name, "BASS_ChannelPlay"))           { B.channelplay = (fn_channelplay)real; return (void *)&w_channelplay; }
  if (!strcmp(name, "BASS_ChannelPause"))          { B.channelpause = (fn_channelpause)real; return (void *)&w_channelpause; }
  if (!strcmp(name, "BASS_ChannelSetAttribute"))   { B.channelsetattribute = (fn_channelsetattribute)real; return (void *)&w_channelsetattribute; }
  if (!strcmp(name, "BASS_Mixer_StreamCreate"))    { B.mixerstreamcreate = (fn_mixerstreamcreate)real; return (void *)&w_mixerstreamcreate; }
  if (!strcmp(name, "BASS_ErrorGetCode"))          { B.errorgetcode = (fn_errorgetcode)real; return real; }
  return NULL;
}

/* dlsym_fake() asks this before its own resolution: the wide plugin loader does
 * not exist in libbass.so, so it can only come from here. */
void *nx_bass_wrap_missing(const char *name) {
  if (name && !strcmp(name, "BASS_PluginLoadW")) {
    debugPrintf("[bass] providing BASS_PluginLoadW (UTF-16 -> UTF-8 shim)\n");
    return (void *)&w_pluginloadw;
  }
  return NULL;
}
