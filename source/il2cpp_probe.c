/* Managed-state probe.
 * never asks for any scene data, while the only C# error has a stripped stack.
 * This file answers the two questions that decide where the fault is, straight
 * from the il2cpp runtime that libil2cpp.so exports:
 *
 *   Application.isPlaying          -- is the managed player loop alive at all?
 *   Time.frameCount / Time.time    -- is it ticking, or frozen at 0?
 *   SceneManager.sceneCount        -- did ANY scene get loaded?
 *
 * Nothing is modified: only getters that Unity itself defines are invoked, from
 * the render thread (the thread that already owns the engine), after attaching it
 * to the il2cpp domain.
 */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
static void *find_class_any(void *dom, const char *ns, const char *cls);
static void nx_exc_tostring(void *exc, char *buf, int cap);
static int sym_name(uintptr_t addr, char *out, int cap);
static void mtab_build(void);
extern void *so_resolve_external(const char *symbol);
extern int   so_patch_code(void *dst, const void *src, size_t len);
#include <switch.h>
extern int   debugPrintf(char *fmt, ...);

/* Defined further down; declared here so the exception formatter can fall back to
 * System.Exception when the derived class does not declare ToString itself. */
static void *find_class_any(void *dom, const char *ns, const char *cls);

/* Bounds-checked readability test for the throw hook: the exception object is
 * untrusted memory from the runtime's point of view, so every dereference is
 * validated against the live memory map first. */
static int nx_rd(uintptr_t a, size_t n) {
  MemoryInfo mi; u32 pi;
  if (!a || a < 0x1000) return 0;
  if (R_FAILED(svcQueryMemory(&mi, &pi, a))) return 0;
  if (mi.type == MemType_Unmapped || !(mi.perm & Perm_R)) return 0;
  return (a + n) <= ((uintptr_t)mi.addr + (uintptr_t)mi.size);
}

typedef void         Il2CppDomain;
typedef void         Il2CppAssembly;
typedef void         Il2CppImage;
typedef void         Il2CppClass;
typedef void         Il2CppObject;
typedef struct { void *method_pointer; void *invoker; } MethodInfo;   /* only the head matters */


static Il2CppObject *invoke_int(const char *asmname, const char *ns, const char *cls,
                                const char *method, int *out_int) {
  static void *(*f_dom_get)(void);
  static void *(*f_thread_attach)(void *);
  static void *(*f_asm_open)(void *, const char *);
  static void *(*f_asm_image)(const void *);
  static void *(*f_class_from_name)(const void *, const char *, const char *);
  static const void *(*f_method_from_name)(void *, const char *, int);
  static Il2CppObject *(*f_invoke)(const void *, void *, void **, void **);
  static void *(*f_unbox)(Il2CppObject *);
  if (!f_dom_get) {
    f_dom_get         = (void *(*)(void))          so_resolve_external("il2cpp_domain_get");
    f_thread_attach   = (void *(*)(void *))        so_resolve_external("il2cpp_thread_attach");
    f_asm_open        = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
    f_asm_image       = (void *(*)(const void *))  so_resolve_external("il2cpp_assembly_get_image");
    f_class_from_name = (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
    f_method_from_name= (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
    f_invoke          = (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
    f_unbox           = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_unbox");
  }
  if (!f_dom_get || !f_thread_attach || !f_asm_open || !f_asm_image ||
      !f_class_from_name || !f_method_from_name || !f_invoke) {
    debugPrintf("[probe] il2cpp API incomplete (dom=%p att=%p asm=%p)\n",
                (void *)f_dom_get, (void *)f_thread_attach, (void *)f_asm_open);
    return NULL;
  }
  void *dom = f_dom_get();
  if (!dom) { debugPrintf("[probe] il2cpp_domain_get() = NULL\n"); return NULL; }
  f_thread_attach(dom);
  void *asm_ = f_asm_open(dom, asmname);
  if (!asm_) { debugPrintf("[probe] assembly '%s' not found\n", asmname); return NULL; }
  const void *img = f_asm_image(asm_);
  void *klass = f_class_from_name(img, ns, cls);
  if (!klass) { debugPrintf("[probe] class %s.%s not found\n", ns, cls); return NULL; }
  const void *mi = f_method_from_name(klass, method, 0);
  if (!mi) { debugPrintf("[probe] %s.%s::%s not found\n", ns, cls, method); return NULL; }
  void *exc = NULL;
  Il2CppObject *ret = f_invoke(mi, NULL, NULL, &exc);
  if (exc) { debugPrintf("[probe] %s.%s::%s threw\n", ns, cls, method); return NULL; }
  if (out_int) {
    *out_int = -12345;
    if (ret && f_unbox) *out_int = *(int *)f_unbox(ret);
  }
  return ret;
}

/* Convert an il2cpp System.String to UTF-8. Il2CppString layout is
 * { Il2CppClass *klass; void *monitor; int32_t length; char16_t chars[]; } */
static void str_to_utf8(Il2CppObject *s, char *out, int cap) {
  out[0] = 0;
  if (!s || !cap) return;
  const int32_t len = *(const int32_t *)((const char *)s + 16);
  const uint16_t *ch = (const uint16_t *)((const char *)s + 20);
  if (len <= 0) return;
  int n = 0;
  for (int32_t i = 0; i < len && n < cap - 1; i++) {
    uint16_t c = ch[i];
    out[n++] = (c >= 32 && c < 127) ? (char)c : '?';
  }
  out[n] = 0;
}

/* One instance call on a boxed/unboxed value type: SceneManager.GetActiveScene()
 * hands back a Scene struct, and Scene.get_name is the only way to know WHICH
 * scene is loaded -- "Splash" and "Title" mean very different things. */
void nx_il2cpp_probe_scene(void) {
  static void *(*f_dom_get)(void);
  static void *(*f_thread_attach)(void *);
  static void *(*f_asm_open)(void *, const char *);
  static void *(*f_asm_image)(const void *);
  static void *(*f_class_from_name)(const void *, const char *, const char *);
  static const void *(*f_method_from_name)(void *, const char *, int);
  static Il2CppObject *(*f_invoke)(const void *, void *, void **, void **);
  static void *(*f_unbox)(Il2CppObject *);
  if (!f_dom_get) {
    f_dom_get          = (void *(*)(void))          so_resolve_external("il2cpp_domain_get");
    f_thread_attach    = (void *(*)(void *))        so_resolve_external("il2cpp_thread_attach");
    f_asm_open         = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
    f_asm_image        = (void *(*)(const void *))  so_resolve_external("il2cpp_assembly_get_image");
    f_class_from_name  = (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
    f_method_from_name = (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
    f_invoke           = (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
    f_unbox            = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_unbox");
  }
  if (!f_dom_get || !f_asm_open || !f_class_from_name || !f_method_from_name || !f_invoke) {
    debugPrintf("[probe] scene probe unavailable\n");
    return;
  }
  void *dom = f_dom_get();
  if (!dom) return;
  if (f_thread_attach) f_thread_attach(dom);
  void *asm_ = f_asm_open(dom, "UnityEngine.CoreModule");
  if (!asm_) return;
  const void *img = f_asm_image(asm_);
  if (!img) return;
  void *klass = f_class_from_name(img, "UnityEngine.SceneManagement", "SceneManager");
  if (!klass) { debugPrintf("[probe] SceneManager not found\n"); return; }
  const void *m_get = f_method_from_name(klass, "GetActiveScene", 0);
  if (!m_get) { debugPrintf("[probe] GetActiveScene not found\n"); return; }
  void *exc = NULL;
  Il2CppObject *boxed = f_invoke(m_get, NULL, NULL, &exc);
  if (exc || !boxed) { debugPrintf("[probe] GetActiveScene threw/failed\n"); return; }
  void *scene_ptr = f_unbox ? f_unbox(boxed) : NULL;
  if (!scene_ptr) { debugPrintf("[probe] Scene unbox failed\n"); return; }
  void *scene_klass = f_class_from_name(img, "UnityEngine.SceneManagement", "Scene");
  if (!scene_klass) { debugPrintf("[probe] Scene type not found\n"); return; }
  const void *m_name = f_method_from_name(scene_klass, "get_name", 0);
  if (!m_name) { debugPrintf("[probe] Scene.get_name not found\n"); return; }
  exc = NULL;
  Il2CppObject *nm = f_invoke(m_name, scene_ptr, NULL, &exc);
  char buf[128];
  if (!exc && nm) { str_to_utf8(nm, buf, sizeof buf); debugPrintf("[probe] active scene = \"%s\"\n", buf); }
  else debugPrintf("[probe] Scene.get_name failed\n");
}

/* Re-run the game's own RuntimeInitializeOnLoadMethod entry points one at a time
 * and capture what comes back. The engine swallows the managed exception and
 * LunarConsole passes an EMPTY stack, so this is the only way left to see the
 * message AND the frames: the exception object is returned by
 * il2cpp_runtime_invoke, and Exception.ToString() on it includes the trace. */
typedef struct { const char *ns, *cls, *method; } BootEntry;

static const BootEntry kBoot[] = {
  { "AstroDX.Utilities",              "SplashWorkaround",        "BeforeSplashScreen" },
  { "AstroDX.Globals",                "RuntimeLogger",           "Initialize" },
  { "AstroDX.Utilities.Extensions",   "Extensions",              "InitializeInvalidFileNameChars" },
  { "AstroDX.Globals",                "LevelDownloadQueue",      "InitializeDeepLinking" },
  { "AstroDX.Globals",                "LevelInstallationListener","ListenToInstallationEvents" },
  { "AstroDX.GameSettings",           "Settings",                "Initialize" },
  { "AstroDX.Utilities",              "InstancedSpriteRenderer", "GenerateMesh" },
};

void nx_il2cpp_probe_boot(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom_get)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_thread_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_image)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_class_from_name)(const void *, const char *, const char *) =
      (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  const void *(*f_method_from_name)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_invoke)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  void *(*f_obj_class)(Il2CppObject *) = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_get_class");
  if (!f_dom_get || !f_asm_open || !f_class_from_name || !f_method_from_name || !f_invoke) {
    debugPrintf("[bootprobe] il2cpp API incomplete\n");
    return;
  }
  void *dom = f_dom_get();
  if (!dom) return;
  if (f_thread_attach) f_thread_attach(dom);
  void *asm_ = f_asm_open(dom, "AstroDX.Runtime");
  if (!asm_) { debugPrintf("[bootprobe] AstroDX.Runtime assembly not found\n"); return; }
  const void *img = f_asm_image(asm_);
  for (unsigned i = 0; i < sizeof kBoot / sizeof *kBoot; i++) {
    void *klass = f_class_from_name(img, kBoot[i].ns, kBoot[i].cls);
    if (!klass) { debugPrintf("[bootprobe] %s.%s : class not found\n", kBoot[i].ns, kBoot[i].cls); continue; }
    const void *mi = f_method_from_name(klass, kBoot[i].method, 0);
    if (!mi) { debugPrintf("[bootprobe] %s.%s::%s : method not found\n",
                           kBoot[i].ns, kBoot[i].cls, kBoot[i].method); continue; }
    void *exc = NULL;
    Il2CppObject *ret = f_invoke(mi, NULL, NULL, &exc);
    (void)ret;
    if (!exc) { debugPrintf("[bootprobe] %s.%s::%s OK\n", kBoot[i].ns, kBoot[i].cls, kBoot[i].method); continue; }
    /* Exception text + trace via ToString(). */
    const void *m_ts = NULL;
    if (f_obj_class) {
      void *ek = f_obj_class(exc);
      if (ek) m_ts = f_method_from_name(ek, "ToString", 0);
    }
    debugPrintf("[bootprobe] %s.%s::%s THREW\n", kBoot[i].ns, kBoot[i].cls, kBoot[i].method);
    if (m_ts) {
      void *exc2 = NULL;
      Il2CppObject *s = f_invoke(m_ts, exc, NULL, &exc2);
      if (!exc2 && s) {
        char buf[900];
        str_to_utf8(s, buf, sizeof buf);
        debugPrintf("[bootprobe]   %s\n", buf);
      }
    }
  }
}

/* Dump the game's own class inventory (filtered): with the managed side finally
 * callable, the remaining unknown is WHICH class threw the boot-time
 * NullReferenceException. Enumerating AstroDX.Runtime gives the real names to aim
 * at instead of guessing. */
void nx_il2cpp_dump_classes(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom_get)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_thread_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_image)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  size_t (*f_ccount)(const void *) = (size_t (*)(const void *)) so_resolve_external("il2cpp_image_get_class_count");
  void *(*f_cget)(const void *, size_t) = (void *(*)(const void *, size_t)) so_resolve_external("il2cpp_image_get_class");
  const char *(*f_cname)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_name");
  const char *(*f_cns)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_namespace");
  if (!f_dom_get || !f_asm_open || !f_asm_image || !f_ccount || !f_cget || !f_cname) {
    debugPrintf("[classes] il2cpp introspection unavailable\n");
    return;
  }
  void *dom = f_dom_get();
  if (!dom) return;
  if (f_thread_attach) f_thread_attach(dom);
  void *asm_ = f_asm_open(dom, "AstroDX.Runtime");
  if (!asm_) { debugPrintf("[classes] AstroDX.Runtime not found\n"); return; }
  const void *img = f_asm_image(asm_);
  if (!img) return;
  size_t n = f_ccount(img);
  debugPrintf("[classes] AstroDX.Runtime types = %u\n", (unsigned)n);
  int shown = 0;
  for (size_t i = 0; i < n && shown < 160; i++) {
    void *k = f_cget(img, i);
    if (!k) continue;
    const char *nm = f_cname(k);
    const char *ns = f_cns ? f_cns(k) : NULL;
    if (!nm) continue;
    /* Only the parts that can own boot/UI state. */
    if (!(strstr(nm, "Splash") || strstr(nm, "Initializer") || strstr(nm, "Bootstrap") ||
          strstr(nm, "Boot")   || strstr(nm, "Title")       || strstr(nm, "Hub") ||
          strstr(nm, "Launcher") || strstr(nm, "Startup") || strstr(nm, "Root"))) continue;
    shown++;
    debugPrintf("[classes] %s%s%s\n", ns && *ns ? ns : "", ns && *ns ? "." : "", nm);
  }
  debugPrintf("[classes] matched %d\n", shown);
}

/* The class inventory named the suspect: AstroDX.Contexts.Hub.Startup. Enumerate
 * its methods and invoke every zero-argument one, reporting OK / THREW plus the
 * exception text and stack. That is the only remaining way to see what the boot
 * flow is actually failing on, since LunarConsole hands us an empty stack. */
void nx_il2cpp_probe_startup(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom_get)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_thread_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_image)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_class_from_name)(const void *, const char *, const char *) =
      (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  const void *(*f_methods)(void *, void **) = (const void *(*)(void *, void **)) so_resolve_external("il2cpp_class_get_methods");
  const char *(*f_mname)(const void *) = (const char *(*)(const void *)) so_resolve_external("il2cpp_method_get_name");
  int (*f_pcount)(const void *) = (int (*)(const void *)) so_resolve_external("il2cpp_method_get_param_count");
  Il2CppObject *(*f_invoke)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  void *(*f_obj_class)(Il2CppObject *) = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_get_class");
  const void *(*f_method_from_name)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  uint32_t (*f_flags)(const void *, uint32_t *) = (uint32_t (*)(const void *, uint32_t *)) so_resolve_external("il2cpp_method_get_flags");
  if (!f_dom_get || !f_asm_open || !f_class_from_name || !f_methods || !f_mname || !f_invoke) {
    debugPrintf("[startup] il2cpp introspection unavailable\n");
    return;
  }
  void *dom = f_dom_get();
  if (!dom) return;
  if (f_thread_attach) f_thread_attach(dom);
  void *asm_ = f_asm_open(dom, "AstroDX.Runtime");
  if (!asm_) return;
  const void *img = f_asm_image(asm_);
  if (!img) return;
  void *klass = f_class_from_name(img, "AstroDX.Contexts.Hub", "Startup");
  if (!klass) { debugPrintf("[startup] AstroDX.Contexts.Hub.Startup not found\n"); return; }
  void *iter = NULL;
  const void *mi;
  while ((mi = f_methods(klass, &iter)) != NULL) {
    const char *nm = f_mname(mi);
    if (!nm) continue;
    const int pc = f_pcount ? f_pcount(mi) : -1;
    debugPrintf("[startup] method %s (%d params)\n", nm, pc);
    if (pc != 0) continue;
    /* STATIC methods only. Invoking an instance method with obj=NULL is what
     * produced the previous run's crash:
     *   FAULT pc=libil2cpp+0xfd261c far=0x28
     * inside the prologue of <Start>b__3_1, which dereferences its `this`. A
     * probe must never take the game down. */
    uint32_t iflags1 = 0; if (f_flags && !(f_flags(mi, &iflags1) & 0x10)) {   /* 0x10 = METHOD_ATTRIBUTE_STATIC */
      debugPrintf("[startup]   -> skipped (instance method)\n");
      continue;
    }
    void *exc = NULL;
    f_invoke(mi, NULL, NULL, &exc);
    if (!exc) { debugPrintf("[startup]   -> OK\n"); continue; }
    const void *m_ts = NULL;
    if (f_obj_class) { void *ek = f_obj_class(exc); if (ek) m_ts = f_method_from_name(ek, "ToString", 0); }
    debugPrintf("[startup]   -> THREW\n");
    if (m_ts) {
      void *e2 = NULL;
      Il2CppObject *s = f_invoke(m_ts, exc, NULL, &e2);
      if (!e2 && s) { char buf[1200]; str_to_utf8(s, buf, sizeof buf); debugPrintf("[startup]   %s\n", buf); }
    }
  }
}

/* Count the scene's Canvases: that decides whether the missing UI is "never
 * built" (0 canvases -> game logic) or "built but not drawn" (>0 -> rendering).
 * Read-only: FindObjectsOfType has no side effects. */
/* Count scene objects of one type. `[canvas] canvases in scene = 0` proved the UI
 * was never built; the question is now whether the loaded scene has ANY content,
 * because a camera-only scene also renders "just a background". */
static int count_objects(void *dom, const char *asmname, const char *ns, const char *cls) {
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_image)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_class_from_name)(const void *, const char *, const char *) =
      (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  void *(*f_class_get_type)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_type");
  Il2CppObject *(*f_type_get_object)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  const void *(*f_method_from_name)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_invoke)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_array_length)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  if (!f_asm_open || !f_class_from_name || !f_class_get_type || !f_type_get_object ||
      !f_method_from_name || !f_invoke || !f_array_length) return -1;
  void *a = f_asm_open(dom, asmname);
  if (!a) return -1;
  const void *img = f_asm_image(a);
  if (!img) return -1;
  void *k = f_class_from_name(img, ns, cls);
  if (!k) return -2;
  void *t = f_class_get_type(k);
  if (!t) return -2;
  Il2CppObject *to = f_type_get_object(t);
  if (!to) return -2;
  void *a2 = f_asm_open(dom, "UnityEngine.CoreModule");
  if (!a2) return -1;
  void *ok = f_class_from_name(f_asm_image(a2), "UnityEngine", "Object");
  if (!ok) return -2;
  const void *m = f_method_from_name(ok, "FindObjectsOfType", 1);
  if (!m) return -3;
  void *args[1] = { to };
  void *exc = NULL;
  Il2CppObject *arr = f_invoke(m, NULL, args, &exc);
  if (exc || !arr) return -4;
  return (int)f_array_length(arr);
}

/* The scene has 8 GameObjects and 1 Camera but NO Canvas: the UI was never built.
 * AstroDX.Contexts.Hub.Startup is an instance MonoBehaviour, so the earlier probe
 * could not touch it. Find the live instance, then invoke Start() on it -- with a
 * real `this` this time -- and report OK / THREW + the exception stack.
 *
 * Il2CppArray layout on 64-bit: { klass, monitor } (16) { bounds } (8)
 * { max_length } (4 + 4 pad) then the elements start at offset 32. */
static int  g_probe_this_ok = 0;
void nx_il2cpp_probe_hubstartup(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom_get)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_thread_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_image)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_class_from_name)(const void *, const char *, const char *) =
      (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  void *(*f_class_get_type)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_type");
  Il2CppObject *(*f_type_get_object)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  const void *(*f_method_from_name)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_invoke)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_array_length)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  void *(*f_obj_class)(Il2CppObject *) = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_get_class");
  if (!f_dom_get || !f_asm_open || !f_class_from_name || !f_class_get_type || !f_type_get_object ||
      !f_method_from_name || !f_invoke || !f_array_length) {
    debugPrintf("[hub] introspection unavailable\n");
    return;
  }
  void *dom = f_dom_get();
  if (!dom) return;
  if (f_thread_attach) f_thread_attach(dom);
  void *a = f_asm_open(dom, "AstroDX.Runtime");
  if (!a) { debugPrintf("[hub] AstroDX.Runtime missing\n"); return; }
  void *klass = f_class_from_name(f_asm_image(a), "AstroDX.Contexts.Hub", "Startup");
  if (!klass) { debugPrintf("[hub] Hub.Startup missing\n"); return; }
  void *type = f_class_get_type(klass);
  Il2CppObject *tobj = type && f_type_get_object ? f_type_get_object(type) : NULL;
  if (!tobj) { debugPrintf("[hub] could not build Type object\n"); return; }
  void *core = f_asm_open(dom, "UnityEngine.CoreModule");
  if (!core) { debugPrintf("[hub] CoreModule missing\n"); return; }
  void *oklass = f_class_from_name(f_asm_image(core), "UnityEngine", "Object");
  if (!oklass) { debugPrintf("[hub] UnityEngine.Object missing\n"); return; }
  const void *m_find = f_method_from_name(oklass, "FindObjectsOfType", 1);
  if (!m_find) { debugPrintf("[hub] FindObjectsOfType missing (stripped)\n"); return; }
  void *args[1] = { tobj };
  void *exc = NULL;
  Il2CppObject *arr = f_invoke(m_find, NULL, args, &exc);
  if (exc || !arr) { debugPrintf("[hub] FindObjectsOfType(Hub.Startup) failed\n"); return; }
  const int n = (int)f_array_length(arr);
  debugPrintf("[hub] Hub.Startup instances in scene = %d\n", n);
  if (n <= 0) return;
  void *self = *(void **)((const char *)arr + 32);   /* element 0 */
  if (!self) { debugPrintf("[hub] element 0 is NULL -- layout assumption wrong\n"); return; }
  if (f_obj_class) {
    void *sk = f_obj_class((Il2CppObject *)self);
    debugPrintf("[hub] instance klass=%p (expected %p)\n", sk, klass);
    g_probe_this_ok = (sk == klass);
  }
  const void *m_start = f_method_from_name(klass, "Start", 0);
  if (!m_start) { debugPrintf("[hub] Start() missing\n"); return; }
  exc = NULL;
  f_invoke(m_start, self, NULL, &exc);
  if (!exc) { debugPrintf("[hub] Start() -> OK\n"); return; }
  debugPrintf("[hub] Start() -> THREW\n");
  if (f_obj_class) {
    void *ek = f_obj_class(exc);
    const void *m_ts = ek ? f_method_from_name(ek, "ToString", 0) : NULL;
    if (m_ts) {
      void *e2 = NULL;
      Il2CppObject *s = f_invoke(m_ts, exc, NULL, &e2);
      if (!e2 && s) { char buf[1500]; str_to_utf8(s, buf, sizeof buf); debugPrintf("[hub] %s\n", buf); }
    }
  }
}

void nx_il2cpp_probe_canvas(void) {
  static void *(*f_dom_get)(void);
  static void *(*f_thread_attach)(void *);
  static void *(*f_asm_open)(void *, const char *);
  static void *(*f_asm_image)(const void *);
  static void *(*f_class_from_name)(const void *, const char *, const char *);
  static void *(*f_class_get_type)(void *);
  static Il2CppObject *(*f_type_get_object)(const void *);
  static const void *(*f_method_from_name)(void *, const char *, int);
  static Il2CppObject *(*f_invoke)(const void *, void *, void **, void **);
  static int32_t (*f_array_length)(Il2CppObject *);
  if (!f_dom_get) {
    f_dom_get          = (void *(*)(void))          so_resolve_external("il2cpp_domain_get");
    f_thread_attach    = (void *(*)(void *))        so_resolve_external("il2cpp_thread_attach");
    f_asm_open         = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
    f_asm_image        = (void *(*)(const void *))  so_resolve_external("il2cpp_assembly_get_image");
    f_class_from_name  = (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
    f_class_get_type   = (void *(*)(void *))        so_resolve_external("il2cpp_class_get_type");
    f_type_get_object  = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
    f_method_from_name = (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
    f_invoke           = (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
    f_array_length     = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  }
  if (!f_dom_get || !f_asm_open || !f_class_from_name || !f_class_get_type ||
      !f_type_get_object || !f_method_from_name || !f_invoke || !f_array_length) {
    debugPrintf("[canvas] introspection unavailable\n");
    return;
  }
  void *dom = f_dom_get();
  if (!dom) return;
  if (f_thread_attach) f_thread_attach(dom);
  void *asm_ = f_asm_open(dom, "UnityEngine.UIModule");
  if (!asm_) { debugPrintf("[canvas] UIModule missing\n"); return; }
  const void *img = f_asm_image(asm_);
  if (!img) return;
  void *klass = f_class_from_name(img, "UnityEngine", "Canvas");
  if (!klass) { debugPrintf("[canvas] Canvas type missing\n"); return; }
  void *type = f_class_get_type(klass);
  if (!type) { debugPrintf("[canvas] Canvas type object missing\n"); return; }
  Il2CppObject *type_obj = f_type_get_object(type);
  if (!type_obj) { debugPrintf("[canvas] System.Type object missing\n"); return; }
  /* UnityEngine.Object.FindObjectsOfType(Type) */
  void *obj_klass = f_class_from_name(f_asm_image(f_asm_open(dom, "UnityEngine.CoreModule")),
                                      "UnityEngine", "Object");
  if (!obj_klass) { debugPrintf("[canvas] Object type missing\n"); return; }
  const void *m_find = f_method_from_name(obj_klass, "FindObjectsOfType", 1);
  if (!m_find) { debugPrintf("[canvas] FindObjectsOfType missing (stripped)\n"); return; }
  void *args[1] = { type_obj };
  void *exc = NULL;
  Il2CppObject *arr = f_invoke(m_find, NULL, args, &exc);
  if (exc || !arr) { debugPrintf("[canvas] FindObjectsOfType failed\n"); return; }
  debugPrintf("[canvas] canvases in scene = %d\n", (int)f_array_length(arr));
  /* How much content does the loaded scene actually have? A camera-only scene
   * renders exactly "a background and nothing else", which is what the screen
   * shows -- so this is the last question worth asking. */
  debugPrintf("[canvas] GameObjects = %d\n", count_objects(dom, "UnityEngine.CoreModule", "UnityEngine", "GameObject"));
  debugPrintf("[canvas] Cameras     = %d\n", count_objects(dom, "UnityEngine.CoreModule", "UnityEngine", "Camera"));
}

void nx_il2cpp_probe(void) {
  static int reported = 0;
  if (reported >= 3) return;
  reported++;
  int playing = -1, scenes = -1, frames = -1;
  invoke_int("UnityEngine.CoreModule", "UnityEngine", "Application", "get_isPlaying", &playing);
  invoke_int("UnityEngine.CoreModule", "UnityEngine.SceneManagement", "SceneManager", "get_sceneCount", &scenes);
  invoke_int("UnityEngine.CoreModule", "UnityEngine", "Time", "get_frameCount", &frames);
  debugPrintf("[probe] isPlaying=%d sceneCount=%d frameCount=%d\n", playing, scenes, frames);
  /* Which assemblies are actually present? A missing AstroDX.Runtime means the
   * managed side never registered its own code at all. */
  if (reported == 1) {
    static void *(*f_dom_get)(void);
    static const void *(*f_domain_assemblies)(void *, unsigned *);
    static void *(*f_asm_image)(const void *);
    static const char *(*f_image_name)(const void *);
    if (!f_dom_get) {
      f_dom_get = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
      f_domain_assemblies = (const void *(*)(void *, unsigned *)) so_resolve_external("il2cpp_domain_get_assemblies");
      f_asm_image = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
      f_image_name = (const char *(*)(const void *)) so_resolve_external("il2cpp_image_get_name");
    }
    if (f_dom_get && f_domain_assemblies && f_asm_image && f_image_name) {
      void *dom = f_dom_get();
      unsigned n = 0;
      const void *const *asms = f_domain_assemblies(dom, &n);
      unsigned shown = 0;
      int has_astrodx = 0;
      for (unsigned i = 0; i < n && shown < 12; i++) {
        const void *img = f_asm_image(asms[i]);
        if (!img) continue;
        const char *nm = f_image_name(img);
        if (!nm) continue;
        if (nm[0] == 'A' && nm[1] == 's') has_astrodx = 1;
        if (shown < 12) { shown++; debugPrintf("[probe] asm[%u] %s\n", i, nm); }
      }
      debugPrintf("[probe] assemblies=%u astrodx_seen=%d\n", n, has_astrodx);
    }
  }
}

/* ---- lifecycle probe -----------------------------------------------------
 * The boot NRE arrives with an EMPTY managed stack (LunarConsole hands us
 * `Exception.StackTrace`, which this build leaves empty), so the throw site has
 * been invisible for a dozen builds. We can, however, drive the very methods
 * Unity drives and catch their exceptions ourselves: il2cpp_runtime_invoke
 * returns the exception object, and Exception.ToString() on it DOES render
 * method names (proved by the IOException we provoked earlier). Enumerate the
 * scene's MonoBehaviours, then invoke Update / LateUpdate / Start / Awake on each
 * with its real `this`, printing any exception plus its ToString().
 *
 * Bounded hard: at most 24 objects and 60 invocations, every call guarded, every
 * exception caught. Nothing is asserted about the result.
 */
static void nx_exc_tostring(void *exc, char *buf, int cap) {
  buf[0] = 0;
  if (!exc) return;
  void *(*f_obj_class)(Il2CppObject *) = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_get_class");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  void *(*f_parent)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_parent");
  if (!f_obj_class || !f_mfn || !f_inv) return;
  void *ek = f_obj_class((Il2CppObject *)exc);
  if (!ek) return;
  /* il2cpp_class_get_method_from_name only sees methods DECLARED on the class, and
   * ToString is declared on System.Exception, so walk the parent chain first. */
  const void *m_ts = NULL;
  void *k = ek;
  for (int depth = 0; depth < 12 && k && !m_ts; depth++) {
    m_ts = f_mfn(k, "ToString", 0);
    if (m_ts) break;
    k = f_parent ? f_parent(k) : NULL;
  }
  if (!m_ts) {
    void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
    if (f_dom) {
      void *dom = f_dom();
      void *exk = dom ? find_class_any(dom, "System", "Exception") : NULL;
      if (exk) m_ts = f_mfn(exk, "ToString", 0);
    }
  }
  if (!m_ts) { debugPrintf("[throw]   (no ToString available)\n"); return; }
  void *e2 = NULL;
  Il2CppObject *s = f_inv(m_ts, exc, NULL, &e2);
  if (e2) { debugPrintf("[throw]   (ToString itself threw)\n"); return; }
  if (!s) { debugPrintf("[throw]   (ToString returned null)\n"); return; }
  str_to_utf8(s, buf, cap);
  if (!buf[0]) debugPrintf("[throw]   (ToString produced empty text)\n");
}
void nx_il2cpp_probe_lifecycle(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom_get)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_img)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_cfn)(const void *, const char *, const char *) =
      (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  void *(*f_ctype)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_type");
  Il2CppObject *(*f_tobj)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_alen)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  void *(*f_oclass)(Il2CppObject *) = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_get_class");
  const char *(*f_cname)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_name");
  const char *(*f_cns)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_namespace");
  if (!f_dom_get || !f_asm_open || !f_cfn || !f_ctype || !f_tobj || !f_mfn || !f_inv ||
      !f_alen || !f_oclass || !f_cname) {
    debugPrintf("[life] introspection unavailable\n");
    return;
  }
  void *dom = f_dom_get();
  if (!dom) return;
  if (f_attach) f_attach(dom);
  void *core = f_asm_open(dom, "UnityEngine.CoreModule");
  if (!core) { debugPrintf("[life] CoreModule missing\n"); return; }
  const void *core_img = f_asm_img(core);
  void *objk = f_cfn(core_img, "UnityEngine", "Object");
  void *mbk = f_cfn(core_img, "UnityEngine", "MonoBehaviour");
  if (!objk || !mbk) { debugPrintf("[life] Object/MonoBehaviour missing\n"); return; }
  const void *m_find = f_mfn(objk, "FindObjectsOfType", 1);
  if (!m_find) { debugPrintf("[life] FindObjectsOfType missing (stripped)\n"); return; }
  void *t = f_ctype(mbk);
  Il2CppObject *to = t ? f_tobj(t) : NULL;
  if (!to) { debugPrintf("[life] MonoBehaviour Type object missing\n"); return; }
  void *args[1] = { to };
  void *exc = NULL;
  Il2CppObject *arr = f_inv(m_find, NULL, args, &exc);
  if (exc || !arr) { debugPrintf("[life] FindObjectsOfType(MonoBehaviour) failed\n"); return; }
  const int n = (int)f_alen(arr);
  debugPrintf("[life] MonoBehaviours in scene = %d\n", n);
  static const char *kNames[4] = { "Update", "LateUpdate", "Start", "Awake" };
  int invocations = 0;
  char buf[1600];
  for (int i = 0; i < n && i < 24; i++) {
    void *comp = *(void **)((const char *)arr + 32 + 8 * i);
    if (!comp) continue;
    void *ck = f_oclass((Il2CppObject *)comp);
    if (!ck) continue;
    const char *nm = f_cname(ck);
    const char *ns = f_cns ? f_cns(ck) : NULL;
    debugPrintf("[life] #%d %s%s%s\n", i, ns && *ns ? ns : "", ns && *ns ? "." : "",
                nm ? nm : "?");
    for (int k = 0; k < 4 && invocations < 60; k++) {
      const void *mi = f_mfn(ck, kNames[k], 0);
      if (!mi) continue;
      invocations++;
      exc = NULL;
      f_inv(mi, comp, NULL, &exc);
      if (!exc) continue;
      nx_exc_tostring(exc, buf, sizeof buf);
      debugPrintf("[life]   %s.%s() THREW\n[life]   %s\n",
                  nm ? nm : "?", kNames[k], buf[0] ? buf : "(ToString unavailable)");
    }
  }
  debugPrintf("[life] done (%d invocations)\n", invocations);
}

/* ---- API surface dump ------------------------------------------------------
 * The lifecycle probe found the UI manager: AstroDX.UI.Management.Navigation,
 * whose Awake() registers screens keyed by TYPE (the duplicate-key message names
 * "AstroDX.Contexts.Hub.Home.HomeScreen"). The boot flow should ask Navigation to
 * show that screen; if we can see Navigation's public methods we can invoke the
 * same entry point ourselves and make the UI appear. Read-only: names and arity
 * only, nothing is called.
 */
static void dump_class_methods(void *dom, const char *asmname, const char *ns, const char *cls) {
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_img)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_cfn)(const void *, const char *, const char *) =
      (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  const void *(*f_methods)(void *, void **) = (const void *(*)(void *, void **)) so_resolve_external("il2cpp_class_get_methods");
  const char *(*f_mname)(const void *) = (const char *(*)(const void *)) so_resolve_external("il2cpp_method_get_name");
  int (*f_pcount)(const void *) = (int (*)(const void *)) so_resolve_external("il2cpp_method_get_param_count");
  uint32_t (*f_flags)(const void *, uint32_t *) = (uint32_t (*)(const void *, uint32_t *)) so_resolve_external("il2cpp_method_get_flags");
  if (!f_asm_open || !f_cfn || !f_methods || !f_mname) {
    debugPrintf("[api] resolve FAILED asm=%p cfn=%p methods=%p mname=%p\n",
                (void *)f_asm_open, (void *)f_cfn, (void *)f_methods, (void *)f_mname);
    return;
  }
  void *a = f_asm_open(dom, asmname);
  if (!a) { debugPrintf("[api] %s assembly missing\n", asmname); return; }
  const void *img = f_asm_img(a);
  if (!img) return;
  void *k = f_cfn(img, ns, cls);
  if (!k) { debugPrintf("[api] %s.%s not found\n", ns, cls); return; }
  int static_n = 0, inst_n = 0, shown = 0;
  void *iter = NULL;
  const void *mi;
  while ((mi = f_methods(k, &iter)) != NULL && shown < 40) {
    const char *nm = f_mname(mi);
    if (!nm) continue;
    const int pc = f_pcount ? f_pcount(mi) : -1;
    uint32_t iflags2 = 0; const uint32_t fl = f_flags ? f_flags(mi, &iflags2) : 0;
    const int is_static = (fl & 0x10) != 0;
    if (is_static) static_n++; else inst_n++;
    shown++;
    debugPrintf("[api] %s.%s: %s(%d)\n", cls, nm, is_static ? "static" : "instance", pc);
  }
  debugPrintf("[api] %s.%s: %d methods (%d static, %d instance)\n", ns, cls, shown, static_n, inst_n);
}

void nx_il2cpp_probe_api(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom_get)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  if (!f_dom_get) { debugPrintf("[api] il2cpp_domain_get unresolved\n"); return; }
  void *dom = f_dom_get();
  if (!dom) { debugPrintf("[api] domain is NULL\n"); return; }
  if (f_attach) f_attach(dom);
  debugPrintf("[api] probe start (dom=%p)\n", dom);
  dump_class_methods(dom, "AstroDX.Runtime", "AstroDX.UI.Management", "Navigation");
  dump_class_methods(dom, "AstroDX.Runtime", "AstroDX.Contexts.Hub", "Startup");
  dump_class_methods(dom, "AstroDX.Runtime", "AstroDX.Contexts.Hub.Home", "HomeScreen");
}

/* ---- UI boot attempt -------------------------------------------------------
 * The API dump gave the real surface:
 *   Navigation.Push(2) / Push(3) / OpenHidden(1|2) / Pop() / ResetStack(1)
 *   HomeScreen.get_Instance (STATIC singleton), HomeScreen.UI_Open()
 * So the boot flow is: Navigation.Push(HomeScreen) -> screen Awake/Start -> UI_Open.
 * Two things are checked here:
 *   1) is a HomeScreen instance alive at all (the static Instance)?
 *   2) if not, ask Navigation to push it ourselves -- exactly the call the game
 *      makes -- and report what happens (including the exception text).
 * Everything is guarded; nothing is called twice.
 */
void nx_il2cpp_probe_uiboot(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom_get)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_img)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_cfn)(const void *, const char *, const char *) =
      (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  void *(*f_ctype)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_type");
  Il2CppObject *(*f_tobj)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_alen)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  const char *(*f_cname)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_name");
  void *(*f_oclass)(Il2CppObject *) = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_get_class");
  if (!f_dom_get || !f_asm_open || !f_cfn || !f_ctype || !f_tobj || !f_mfn || !f_inv || !f_alen) {
    debugPrintf("[uiboot] introspection unavailable\n");
    return;
  }
  void *dom = f_dom_get();
  if (!dom) return;
  if (f_attach) f_attach(dom);
  void *a = f_asm_open(dom, "AstroDX.Runtime");
  if (!a) { debugPrintf("[uiboot] AstroDX.Runtime missing\n"); return; }
  const void *img = f_asm_img(a);
  if (!img) return;
  void *home = f_cfn(img, "AstroDX.Contexts.Hub.Home", "HomeScreen");
  void *nav = f_cfn(img, "AstroDX.UI.Management", "Navigation");
  if (!home || !nav) { debugPrintf("[uiboot] HomeScreen/Navigation missing\n"); return; }

  /* 1) does the singleton exist? */
  const void *m_inst = f_mfn(home, "get_Instance", 0);
  void *exc = NULL;
  Il2CppObject *inst = m_inst ? f_inv(m_inst, NULL, NULL, &exc) : NULL;
  debugPrintf("[uiboot] HomeScreen.Instance = %p%s\n", (void *)inst,
              (m_inst && !exc) ? "" : " (getter unavailable)");

  /* 2) find the live Navigation component */
  void *core = f_asm_open(dom, "UnityEngine.CoreModule");
  if (!core) { debugPrintf("[uiboot] CoreModule missing\n"); return; }
  const void *core_img = f_asm_img(core);
  void *objk = f_cfn(core_img, "UnityEngine", "Object");
  const void *m_find = objk ? f_mfn(objk, "FindObjectsOfType", 1) : NULL;
  if (!m_find) { debugPrintf("[uiboot] FindObjectsOfType missing\n"); return; }
  void *navt = f_ctype(nav);
  Il2CppObject *navto = navt ? f_tobj(navt) : NULL;
  if (!navto) { debugPrintf("[uiboot] Navigation Type missing\n"); return; }
  void *args1[1] = { navto };
  exc = NULL;
  Il2CppObject *navarr = f_inv(m_find, NULL, args1, &exc);
  const int navn = (navarr && !exc) ? (int)f_alen(navarr) : -1;
  debugPrintf("[uiboot] Navigation instances = %d\n", navn);
  if (navn <= 0) return;
  void *navobj = *(void **)((const char *)navarr + 32);
  if (!navobj) { debugPrintf("[uiboot] Navigation element NULL\n"); return; }
  if (f_cname && f_oclass) {
    void *ck = f_oclass((Il2CppObject *)navobj);
    debugPrintf("[uiboot] nav obj class = %s\n", ck && f_cname(ck) ? f_cname(ck) : "?");
  }

  /* 3) if the screen is missing, push it the way the game would */
  if (inst) { debugPrintf("[uiboot] screen already instantiated; no push needed\n"); return; }
  Il2CppObject *hometo = f_tobj(f_ctype(home));
  if (!hometo) { debugPrintf("[uiboot] HomeScreen Type missing\n"); return; }
  const void *m_push2 = f_mfn(nav, "Push", 2);
  const void *m_push3 = f_mfn(nav, "Push", 3);
  debugPrintf("[uiboot] Push(2)=%p Push(3)=%p\n", (void *)m_push2, (void *)m_push3);
  const void *m_use = m_push2 ? m_push2 : m_push3;
  if (!m_use) { debugPrintf("[uiboot] no Push overload found\n"); return; }
  void *pargs[3] = { hometo, NULL, NULL };
  exc = NULL;
  f_inv(m_use, navobj, pargs, &exc);
  if (exc) {
    char buf[1200];
    nx_exc_tostring(exc, buf, sizeof buf);
    debugPrintf("[uiboot] Push(HomeScreen) THREW\n[uiboot] %s\n", buf[0] ? buf : "(no text)");
    return;
  }
  debugPrintf("[uiboot] Push(HomeScreen) -> OK\n");
  /* 4) did it appear? */
  exc = NULL;
  Il2CppObject *inst2 = m_inst ? f_inv(m_inst, NULL, NULL, &exc) : NULL;
  debugPrintf("[uiboot] HomeScreen.Instance after push = %p\n", (void *)inst2);
}

/* ---- generic-aware navigation attempt --------------------------------------
 * The first Push attempt failed with
 *   System.ExecutionEngineException: ... 'Navigation::Push' for which no
 *   ahead of time (AOT) code was generated
 * because il2cpp_class_get_method_from_name returns the OPEN GENERIC definition
 * (Push<TScreen>) and this build has no runtime generic compiler. The inflated
 * instantiation only exists where the game itself calls it.
 *
 * So: find a NON-generic navigation entry that takes a Type and call that.
 * ResetStack(1) and OpenHidden(1|2) are the candidates. Each method is printed
 * with its genericness and parameter names first, so the log names exactly what
 * was available.
 */
void nx_il2cpp_probe_navtype(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom_get)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_img)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_cfn)(const void *, const char *, const char *) =
      (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  void *(*f_ctype)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_type");
  Il2CppObject *(*f_tobj)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  const void *(*f_methods)(void *, void **) = (const void *(*)(void *, void **)) so_resolve_external("il2cpp_class_get_methods");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  const char *(*f_mname)(const void *) = (const char *(*)(const void *)) so_resolve_external("il2cpp_method_get_name");
  const char *(*f_pname)(const void *, int) = (const char *(*)(const void *, int)) so_resolve_external("il2cpp_method_get_param_name");
  int (*f_pcount)(const void *) = (int (*)(const void *)) so_resolve_external("il2cpp_method_get_param_count");
  int (*f_isgen)(const void *) = (int (*)(const void *)) so_resolve_external("il2cpp_method_is_generic");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_alen)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  if (!f_dom_get || !f_asm_open || !f_cfn || !f_ctype || !f_tobj || !f_mfn || !f_inv || !f_alen) {
    debugPrintf("[nav] introspection unavailable\n");
    return;
  }
  void *dom = f_dom_get();
  if (!dom) return;
  if (f_attach) f_attach(dom);
  void *a = f_asm_open(dom, "AstroDX.Runtime");
  if (!a) { debugPrintf("[nav] AstroDX.Runtime missing\n"); return; }
  const void *img = f_asm_img(a);
  void *home = f_cfn(img, "AstroDX.Contexts.Hub.Home", "HomeScreen");
  void *nav = f_cfn(img, "AstroDX.UI.Management", "Navigation");
  if (!home || !nav) { debugPrintf("[nav] classes missing\n"); return; }

  /* print every Navigation method with genericness + parameter names */
  if (f_methods && f_mname && f_pcount && f_isgen && f_pname) {
    void *iter = NULL; const void *mi; int shown = 0;
    while ((mi = f_methods(nav, &iter)) != NULL && shown < 24) {
      const char *nm = f_mname(mi);
      if (!nm) continue;
      shown++;
      const int pc = f_pcount(mi);
      const int gen = f_isgen(mi);
      char params[192]; int off = 0; params[0] = 0;
      for (int k = 0; k < pc && off < 160; k++) {
        const char *pn = f_pname(mi, k);
        int w = snprintf(params + off, sizeof params - (size_t)off, "%s%s", k ? "," : "",
                         pn ? pn : "?");
        if (w > 0) off += w;
      }
      debugPrintf("[nav] %s(%s) generic=%d\n", nm, params, gen);
    }
  }

  void *hometype = f_ctype(home);
  Il2CppObject *hometo = hometype ? f_tobj(hometype) : NULL;
  if (!hometo) { debugPrintf("[nav] HomeScreen Type missing\n"); return; }
  /* find the live Navigation component */
  void *core = f_asm_open(dom, "UnityEngine.CoreModule");
  const void *core_img = core ? f_asm_img(core) : NULL;
  void *objk = core_img ? f_cfn(core_img, "UnityEngine", "Object") : NULL;
  const void *m_find = objk ? f_mfn(objk, "FindObjectsOfType", 1) : NULL;
  void *navto = f_tobj(f_ctype(nav));
  if (!m_find || !navto) { debugPrintf("[nav] cannot enumerate Navigation\n"); return; }
  void *args1[1] = { navto };
  void *exc = NULL;
  Il2CppObject *arr = f_inv(m_find, NULL, args1, &exc);
  if (!arr || exc || f_alen(arr) <= 0) { debugPrintf("[nav] no Navigation instance\n"); return; }
  void *navobj = *(void **)((const char *)arr + 32);

  /* try the non-generic entries that take one argument, in order */
  /* The parameter dump showed the real non-generic entries:
   *   Push(screenType, data, animate)   generic=0
   *   OpenHidden(screenType, data)      generic=0
   * ResetStack takes a navigationStack, NOT a Type -- calling it with a Type is
   * what crashed the previous run (libil2cpp+0x12167dc). Only these two are
   * valid targets now.
   */
  char buf[1100];
  /* 1) Push(screenType, data, animate) */
  {
    const void *mi = f_mfn(nav, "Push", 3);
    if (mi && (!f_isgen || !f_isgen(mi))) {
      int32_t animate = 0;
      void *pargs[3] = { hometo, NULL, &animate };
      debugPrintf("[nav] calling Push(HomeScreen, null, false)\n");
      exc = NULL;
      f_inv(mi, navobj, pargs, &exc);
      if (!exc) {
        debugPrintf("[nav] Push(HomeScreen,null,false) -> OK\n");
        const void *m_inst2 = f_mfn(home, "get_Instance", 0);
        void *e3 = NULL;
        Il2CppObject *i2 = m_inst2 ? f_inv(m_inst2, NULL, NULL, &e3) : NULL;
        debugPrintf("[nav] HomeScreen.Instance now = %p\n", (void *)i2);
        /* The screen is instantiated but its buttons appear dead: the only
         * Clickable in the scene has a NULL "click" field. UI_Open() is the
         * screen's own "become visible" hook -- run it, then the wiring state
         * can be reported by the next probe. */
        if (i2) {
          const void *m_open = f_mfn(home, "UI_Open", 0);
          if (m_open) {
            void *e4 = NULL;
            f_inv(m_open, i2, NULL, &e4);
            debugPrintf("[nav] HomeScreen.UI_Open() %s\n", e4 ? "THREW" : "OK");
            if (e4) {
              char b2[700];
              nx_exc_tostring(e4, b2, sizeof b2);
              debugPrintf("[nav] %s\n", b2[0] ? b2 : "(no text)");
            }
          } else {
            debugPrintf("[nav] HomeScreen.UI_Open missing\n");
          }
        }
        return;
      }
      nx_exc_tostring(exc, buf, sizeof buf);
      debugPrintf("[nav] Push(HomeScreen,null,false) THREW\n[nav] %s\n", buf[0] ? buf : "(no text)");
    } else {
      debugPrintf("[nav] Push(3) missing or generic\n");
    }
  }
  /* 2) OpenHidden(screenType, data) */
  {
    const void *mi = f_mfn(nav, "OpenHidden", 2);
    if (mi && (!f_isgen || !f_isgen(mi))) {
      void *pargs[2] = { hometo, NULL };
      debugPrintf("[nav] calling OpenHidden(HomeScreen, null)\n");
      exc = NULL;
      f_inv(mi, navobj, pargs, &exc);
      if (!exc) {
        debugPrintf("[nav] OpenHidden(HomeScreen,null) -> OK\n");
        const void *m_inst2 = f_mfn(home, "get_Instance", 0);
        void *e3 = NULL;
        Il2CppObject *i2 = m_inst2 ? f_inv(m_inst2, NULL, NULL, &e3) : NULL;
        debugPrintf("[nav] HomeScreen.Instance now = %p\n", (void *)i2);
        return;
      }
      nx_exc_tostring(exc, buf, sizeof buf);
      debugPrintf("[nav] OpenHidden(HomeScreen,null) THREW\n[nav] %s\n", buf[0] ? buf : "(no text)");
    } else {
      debugPrintf("[nav] OpenHidden(2) missing or generic\n");
    }
  }
}

/* ---- input state probe -----------------------------------------------------
 * The UI is finally on screen, so the remaining question is why input does
 * nothing. Two candidates: (a) the new Input System has no Touchscreen/Keyboard
 * device at all (then no injected event can ever become a UI press), or (b) the
 * scene's EventSystem is missing/without a module. Both are read-only queries.
 *
 * Types are located by scanning ALL loaded assemblies, because EventSystem lives
 * in UnityEngine.UI.dll and InputSystem in Unity.InputSystem.dll -- guessing the
 * assembly is how earlier probes returned nothing.
 */
static void *find_class_any(void *dom, const char *ns, const char *cls) {
  static void *(*f_asm_imgs)(void *, unsigned *);
  static void *(*f_img)(const void *);
  static void *(*f_cfn)(const void *, const char *, const char *);
  if (!f_asm_imgs) {
    f_asm_imgs = (void *(*)(void *, unsigned *)) so_resolve_external("il2cpp_domain_get_assemblies");
    f_img      = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
    f_cfn      = (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  }
  if (!f_asm_imgs || !f_img || !f_cfn) return NULL;
  unsigned n = 0;
  const void *const *asms = f_asm_imgs(dom, &n);
  for (unsigned i = 0; i < n; i++) {
    const void *img = f_img(asms[i]);
    if (!img) continue;
    void *k = f_cfn(img, ns, cls);
    if (k) return k;
  }
  return NULL;
}

void nx_il2cpp_probe_input(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_alen)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  if (!f_dom || !f_mfn || !f_inv) { debugPrintf("[input] introspection unavailable\n"); return; }
  void *dom = f_dom();
  if (!dom) return;
  if (f_attach) f_attach(dom);

  struct { const char *ns, *cls, *prop; } want[5] = {
    { "UnityEngine.EventSystems", "EventSystem", "get_current" },
    { "UnityEngine.InputSystem",  "Touchscreen", "get_current" },
    { "UnityEngine.InputSystem",  "Keyboard",    "get_current" },
    { "UnityEngine.InputSystem",  "Mouse",       "get_current" },
    { "UnityEngine.InputSystem",  "Gamepad",     "get_current" },
  };
  for (int i = 0; i < 5; i++) {
    void *k = find_class_any(dom, want[i].ns, want[i].cls);
    if (!k) { debugPrintf("[input] %s.%s : type not found\n", want[i].ns, want[i].cls); continue; }
    const void *m = f_mfn(k, want[i].prop, 0);
    if (!m) { debugPrintf("[input] %s.%s : %s not found\n", want[i].ns, want[i].cls, want[i].prop); continue; }
    void *exc = NULL;
    Il2CppObject *r = f_inv(m, NULL, NULL, &exc);
    debugPrintf("[input] %s = %p%s\n", want[i].cls, (void *)r, exc ? " (threw)" : "");
  }
  /* device count */
  void *is = find_class_any(dom, "UnityEngine.InputSystem", "InputSystem");
  if (is) {
    const void *m = f_mfn(is, "get_devices", 0);
    if (m) {
      void *exc = NULL;
      Il2CppObject *arr = f_inv(m, NULL, NULL, &exc);
      debugPrintf("[input] InputSystem.devices = %d%s\n",
                  (arr && !exc) ? (int)f_alen(arr) : -1, exc ? " (threw)" : "");
    } else {
      debugPrintf("[input] InputSystem.get_devices not found\n");
    }
  } else {
    debugPrintf("[input] InputSystem type not found\n");
  }
}

/* ---- input device fix ------------------------------------------------------
 * The probe answered the input question outright:
 *   EventSystem = alive, Keyboard = alive, but Touchscreen = 0x0
 * so the new Input System has NO touchscreen device and no injected touch can
 * ever become a UI press. Unity only creates it when the platform reports touch,
 * and that path is exactly the one that never fires here.
 *
 * InputSystem.AddDevice(string layout, string name, int variants) is the
 * non-generic way to create one. This probe lists the available overloads, then
 * tries AddDevice("Touchscreen") and re-reads Touchscreen.current.
 */
void nx_il2cpp_probe_touchdev(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  const void *(*f_methods)(void *, void **) = (const void *(*)(void *, void **)) so_resolve_external("il2cpp_class_get_methods");
  const char *(*f_mname)(const void *) = (const char *(*)(const void *)) so_resolve_external("il2cpp_method_get_name");
  const char *(*f_pname)(const void *, int) = (const char *(*)(const void *, int)) so_resolve_external("il2cpp_method_get_param_name");
  int (*f_pcount)(const void *) = (int (*)(const void *)) so_resolve_external("il2cpp_method_get_param_count");
  int (*f_isgen)(const void *) = (int (*)(const void *)) so_resolve_external("il2cpp_method_is_generic");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  Il2CppObject *(*f_newstr)(const char *) = (Il2CppObject *(*)(const char *)) so_resolve_external("il2cpp_string_new");
  if (!f_dom || !f_mfn || !f_inv) { debugPrintf("[touch] introspection unavailable\n"); return; }
  void *dom = f_dom();
  if (!dom) return;
  if (f_attach) f_attach(dom);
  void *is = find_class_any(dom, "UnityEngine.InputSystem", "InputSystem");
  if (!is) { debugPrintf("[touch] InputSystem type not found\n"); return; }

  /* list AddDevice overloads */
  if (f_methods && f_mname && f_pcount) {
    void *iter = NULL; const void *mi; int shown = 0;
    while ((mi = f_methods(is, &iter)) != NULL && shown < 120) {
      const char *nm = f_mname(mi);
      if (!nm || strncmp(nm, "AddDevice", 9) != 0) continue;
      shown++;
      const int pc = f_pcount(mi);
      const int gen = f_isgen ? f_isgen(mi) : -1;
      char prm[160]; int off = 0; prm[0] = 0;
      for (int k = 0; k < pc && off < 130; k++) {
        const char *pn = f_pname ? f_pname(mi, k) : NULL;
        int w = snprintf(prm + off, sizeof prm - (size_t)off, "%s%s", k ? "," : "", pn ? pn : "?");
        if (w > 0) off += w;
      }
      debugPrintf("[touch] AddDevice(%s) generic=%d\n", prm, gen);
    }
    if (!shown) debugPrintf("[touch] no AddDevice overloads listed\n");
  }

  void *ts = find_class_any(dom, "UnityEngine.InputSystem", "Touchscreen");
  if (!ts) { debugPrintf("[touch] Touchscreen type not found\n"); return; }

  /* clear any current, then try the non-generic AddDevice(string,string,int) */
  const void *m_add = f_mfn(is, "AddDevice", 3);
  if (!m_add) m_add = f_mfn(is, "AddDevice", 2);
  if (!m_add) m_add = f_mfn(is, "AddDevice", 1);
  if (!m_add) { debugPrintf("[touch] AddDevice not found\n"); return; }
  const int gen = f_isgen ? f_isgen(m_add) : -1;
  debugPrintf("[touch] using AddDevice generic=%d\n", gen);
  if (gen) { debugPrintf("[touch] AddDevice is generic -- cannot use\n"); return; }
  Il2CppObject *layout = f_newstr ? f_newstr("Touchscreen") : NULL;
  if (!layout) { debugPrintf("[touch] cannot allocate layout string\n"); return; }
  void *pargs[3] = { layout, NULL, NULL };
  int32_t zero = 0;
  pargs[2] = &zero;
  void *exc = NULL;
  Il2CppObject *dev = f_inv(m_add, NULL, pargs, &exc);
  if (exc) {
    char buf[900];
    nx_exc_tostring(exc, buf, sizeof buf);
    debugPrintf("[touch] AddDevice(Touchscreen) THREW\n[touch] %s\n", buf[0] ? buf : "(no text)");
    return;
  }
  debugPrintf("[touch] AddDevice(Touchscreen) -> %p\n", (void *)dev);
  const void *m_cur = f_mfn(ts, "get_current", 0);
  void *e2 = NULL;
  Il2CppObject *cur = m_cur ? f_inv(m_cur, NULL, NULL, &e2) : NULL;
  debugPrintf("[touch] Touchscreen.current now = %p\n", (void *)cur);
}

/* ---- legacy-input visibility ------------------------------------------------
 * Unity parses our MotionEvent (source/pointerCount/action/x/y/pressure) yet
 * nativeInjectEvent answers false and no Touchscreen ever appears. Two very
 * different failures produce that, and this tells them apart:
 *   Input.touchCount > 0  -> the event DID reach Unity's legacy input; only the
 *                            new Input System ignores it, so the fix is device
 *                            feeding, not injection.
 *   touchCount stays 0    -> the engine drops the event before any input system
 *                            sees it, so the injection call is what must change.
 * Printed every 30 frames for a bounded window; the user taps during it.
 */
void nx_il2cpp_probe_legacy_input(void) {
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  if (!f_dom || !f_mfn || !f_inv) return;
  void *dom = f_dom();
  if (!dom) return;
  void *k = find_class_any(dom, "UnityEngine", "Input");
  if (!k) { debugPrintf("[lin] UnityEngine.Input not found\n"); return; }
  const void *m_tc = f_mfn(k, "get_touchCount", 0);
  if (!m_tc) { debugPrintf("[lin] Input.get_touchCount not found\n"); return; }
  void *exc = NULL;
  Il2CppObject *r = f_inv(m_tc, NULL, NULL, &exc);
  if (exc || !r) { debugPrintf("[lin] touchCount unavailable\n"); return; }
  /* boxed int32: value sits after the 16-byte object header */
  const int32_t n = *(const int32_t *)((const char *)r + 16);
  static int32_t last = -1; static int printed = 0;
  if (n != last && printed < 40) { printed++; last = n;
    debugPrintf("[lin] Input.touchCount -> %d\n", (int)n); }
}

/* ---- game input architecture -----------------------------------------------
 * Input.touchCount never changed once, so no injected event reaches the legacy
 * input layer, and the new Input System has no device to feed. Before choosing a
 * fix, name the classes the GAME uses for pointer input: AstroDX.Runtime is fully
 * enumerable and its type names say whether it reads Touchscreen, the legacy
 * Input, or raw screen positions.
 */
void nx_il2cpp_probe_input_classes(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_img)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_tobj)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  size_t (*f_ccount)(const void *) = (size_t (*)(const void *)) so_resolve_external("il2cpp_image_get_class_count");
  void *(*f_cget)(const void *, size_t) = (void *(*)(const void *, size_t)) so_resolve_external("il2cpp_image_get_class");
  const char *(*f_cname)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_name");
  const char *(*f_cns)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_namespace");
  if (!f_dom || !f_asm_open || !f_ccount || !f_cget || !f_cname) {
    debugPrintf("[inpcls] introspection unavailable\n");
    return;
  }
  void *dom = f_dom();
  if (!dom) return;
  void *a = f_asm_open(dom, "AstroDX.Runtime");
  if (!a) return;
  const void *img = f_asm_img(a);
  if (!img) return;
  const size_t n = f_ccount(img);
  int shown = 0;
  for (size_t i = 0; i < n && shown < 60; i++) {
    void *k = f_cget(img, i);
    const char *nm = k ? f_cname(k) : NULL;
    if (!nm) continue;
    const char *ns = f_cns ? f_cns(k) : NULL;
    if (!(strstr(nm, "Input") || strstr(nm, "Touch") || strstr(nm, "Pointer") ||
          strstr(nm, "Gesture") || strstr(nm, "Hand") || strstr(nm, "Raycast") ||
          strstr(nm, "Click") || strstr(nm, "Cursor"))) continue;
    shown++;
    debugPrintf("[inpcls] %s%s%s\n", ns && *ns ? ns : "", ns && *ns ? "." : "", nm);
  }
  debugPrintf("[inpcls] matched %d of %u types\n", shown, (unsigned)n);
}

/* ---- input API surface -----------------------------------------------------
 * Two classes decide the remaining options:
 *   AstroDX.UI.Clickable                     -- the uGUI component the hub UI uses
 *   AstroDX.Contexts.Gameplay.Input.TouchInputProvider -- what gameplay reads
 * Their method names say whether we can (a) drive clicks programmatically from
 * the port, or (b) must repair engine-level touch delivery. Read-only dump.
 */
void nx_il2cpp_probe_input_api(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  if (!f_dom) return;
  void *dom = f_dom();
  if (!dom) return;
  if (f_attach) f_attach(dom);
  dump_class_methods(dom, "AstroDX.Runtime", "AstroDX.UI", "Clickable");
  dump_class_methods(dom, "AstroDX.Runtime", "AstroDX.Contexts.Gameplay.Input", "TouchInputProvider");
  dump_class_methods(dom, "AstroDX.Runtime", "AstroDX.Contexts.Gameplay.Input", "InputProvider");
}


/* ---- synthetic UI click ----------------------------------------------------
 * The engine drops every injected event (Input.touchCount never left 0 across
 * 2223 injections), so no input system can ever see a tap. But AstroDX.UI.Clickable
 * exposes exactly one handler:
 *     Clickable.OnPointerClick(PointerEventData)
 * so the port can deliver a click itself: find the Clickable whose screen position
 * is nearest the finger and invoke its handler with a PointerEventData built from
 * the live EventSystem.
 *
 * Screen position: for a ScreenSpaceOverlay canvas the transform's world position
 * already IS the screen position, which is what this compares against.
 */
static void *g_click_ped = NULL;      /* cached PointerEventData */
static int   g_click_ready = 0;       /* 0 unset, 1 ok, -1 unavailable */

static int click_init(void) {
  if (g_click_ready) return g_click_ready > 0;
  g_click_ready = -1;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  void *(*f_objc)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_object_new");
  if (!f_dom || !f_mfn || !f_inv) return 0;
  void *dom = f_dom();
  if (!dom) return 0;
  void *es = find_class_any(dom, "UnityEngine.EventSystems", "EventSystem");
  void *ped = find_class_any(dom, "UnityEngine.EventSystems", "PointerEventData");
  if (!es || !ped) { debugPrintf("[click] EventSystem/PointerEventData missing\n"); return 0; }
  /* EventSystem.current */
  const void *m_cur = f_mfn(es, "get_current", 0);
  void *exc = NULL;
  Il2CppObject *sys = m_cur ? f_inv(m_cur, NULL, NULL, &exc) : NULL;
  if (!sys || exc) { debugPrintf("[click] EventSystem.current is null\n"); return 0; }
  /* new PointerEventData(EventSystem) */
  const void *m_ctor = f_mfn(ped, ".ctor", 1);
  if (!m_ctor) { debugPrintf("[click] PointerEventData ctor missing\n"); return 0; }
  void *args[1] = { sys };
  exc = NULL;
  Il2CppObject *obj = (Il2CppObject *)f_objc(ped);
  if (!obj) { debugPrintf("[click] PointerEventData alloc failed\n"); return 0; }
  f_inv(m_ctor, obj, args, &exc);
  if (exc) { debugPrintf("[click] PointerEventData ctor threw\n"); return 0; }
  g_click_ped = obj;
  g_click_ready = 1;
  debugPrintf("[click] synthetic click ready (eventSystem=%p)\n", (void *)sys);
  return 1;
}

/* Called from the touch pipeline on ACTION_DOWN. Never blocks, never throws out. */
void nx_click_at(float sx, float sy) {
  if (!click_init()) return;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_alen)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  void *(*f_ctype)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_type");
  Il2CppObject *(*f_tobj)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  if (!f_dom || !f_mfn || !f_inv || !f_alen || !f_ctype || !f_tobj) return;
  void *dom = f_dom();
  if (!dom) return;
  void *click = find_class_any(dom, "AstroDX.UI", "Clickable");
  if (!click) return;
  void *objs_klass = find_class_any(dom, "UnityEngine", "Object");
  if (!objs_klass) return;
  const void *m_find = f_mfn(objs_klass, "FindObjectsOfType", 1);
  if (!m_find) return;
  Il2CppObject *cto = f_tobj(f_ctype(click));
  if (!cto) return;
  void *a1[1] = { cto };
  void *exc = NULL;
  Il2CppObject *arr = f_inv(m_find, NULL, a1, &exc);
  if (exc || !arr) return;
  const int n = (int)f_alen(arr);
  if (n <= 0) { static int w = 0; if (!w) { w = 1; debugPrintf("[click] no Clickable in scene\n"); } return; }
  const void *m_tr = f_mfn(click, "get_transform", 0);
  void *tr_klass = find_class_any(dom, "UnityEngine", "Transform");
  const void *m_pos = tr_klass ? f_mfn(tr_klass, "get_position", 0) : NULL;
  const void *m_click = f_mfn(click, "OnPointerClick", 1);
  if (!m_tr || !m_pos || !m_click) { debugPrintf("[click] missing transform/position/handler\n"); return; }
  float best = 1e9f; int best_i = -1;
  for (int i = 0; i < n && i < 64; i++) {
    void *comp = *(void **)((const char *)arr + 32 + 8 * i);
    if (!comp) continue;
    exc = NULL;
    Il2CppObject *tr = f_inv(m_tr, comp, NULL, &exc);
    if (!tr || exc) continue;
    exc = NULL;
    Il2CppObject *v3 = f_inv(m_pos, tr, NULL, &exc);
    if (!v3 || exc) continue;
    const float *f = (const float *)((const char *)v3 + 16);   /* boxed Vector3 */
    const float dx = f[0] - sx, dy = f[1] - sy;
    const float d = dx * dx + dy * dy;
    if (d < best) { best = d; best_i = i; }
  }
  if (best_i < 0) { debugPrintf("[click] no clickable position resolved\n"); return; }
  void *target = *(void **)((const char *)arr + 32 + 8 * best_i);
  exc = NULL;
  void *ca[1] = { g_click_ped };
  f_inv(m_click, target, ca, &exc);
  const float dist = best > 0 ? (float)__builtin_sqrt((double)best) : 0.0f;
  debugPrintf("[click] tap %.0f,%.0f -> Clickable#%d dist=%.0f %s\n",
              (double)sx, (double)sy, best_i, (double)dist, exc ? "THREW" : "OK");
  if (exc) {
    char buf[700];
    nx_exc_tostring(exc, buf, sizeof buf);
    debugPrintf("[click] %s\n", buf[0] ? buf : "(no text)");
  }
}

/* ---- real button click -----------------------------------------------------
 * The first bridge found exactly ONE AstroDX.UI.Clickable and called it, but the
 * distances were 700-1400 px -- i.e. its transform position is not a screen
 * position, and the "Library" button the player sees is most likely a plain
 * UnityEngine.UI.Button whose action is its onClick UnityEvent.
 *
 * This version converts each candidate's transform position with
 * RectTransformUtility.WorldToScreenPoint(null, world) (the correct conversion for
 * Screen-Space-Overlay canvases, and it also removes canvas scaling), logs every
 * candidate with its converted position, and on a tap invokes
 *     Button.onClick.Invoke()
 * which is exactly what a real press does. Clickable.OnPointerClick stays as a
 * fallback for elements that are not Buttons.
 */
static int vec2_to_screen(void *dom, const float *world3, float *out2) {
  void *rtu = find_class_any(dom, "UnityEngine", "RectTransformUtility");
  if (!rtu) return 0;
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void * , void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  if (!f_mfn || !f_inv) return 0;
  const void *m = f_mfn(rtu, "WorldToScreenPoint", 2);
  if (!m) return 0;
  /* Vector3 and Vector2 are value types: pass pointers to raw data. */
  float v3[3] = { world3[0], world3[1], world3[2] };
  float v2[2] = { 0, 0 };
  void *args[2] = { NULL, v3 };
  void *exc = NULL;
  uint8_t boxed[64];
  Il2CppObject *r = f_inv(m, NULL, args, &exc);
  if (exc || !r) return 0;
  const float *out = (const float *)((const char *)r + 16);
  (void)boxed;
  out2[0] = out[0]; out2[1] = out[1];
  (void)v2;
  return 1;
}

void nx_click_at2(float sx, float sy) {
  static int inited = 0;
  if (!inited) { if (!click_init()) return; inited = 1; }
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_alen)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  void *(*f_ctype)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_type");
  Il2CppObject *(*f_tobj)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  void *(*f_oclass)(Il2CppObject *) = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_get_class");
  const char *(*f_cname)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_name");
  if (!f_dom || !f_mfn || !f_inv || !f_alen || !f_ctype || !f_tobj) return;
  void *dom = f_dom();
  if (!dom) return;
  void *objs = find_class_any(dom, "UnityEngine", "Object");
  void *btn = find_class_any(dom, "UnityEngine.UI", "Button");
  void *trk = find_class_any(dom, "UnityEngine", "Transform");
  void *click = find_class_any(dom, "AstroDX.UI", "Clickable");
  if (!objs || !btn || !trk) { debugPrintf("[btn] missing Button/Transform\n"); return; }
  const void *m_find = f_mfn(objs, "FindObjectsOfType", 1);
  const void *m_tr = f_mfn(btn, "get_transform", 0);
  const void *m_pos = f_mfn(trk, "get_position", 0);
  const void *m_onclick = f_mfn(btn, "get_onClick", 0);
  if (!m_find || !m_tr || !m_pos || !m_onclick) { debugPrintf("[btn] Button API incomplete\n"); return; }
  Il2CppObject *bto = f_tobj(f_ctype(btn));
  if (!bto) return;
  void *a1[1] = { bto };
  void *exc = NULL;
  Il2CppObject *arr = f_inv(m_find, NULL, a1, &exc);
  if (exc || !arr) { debugPrintf("[btn] FindObjectsOfType(Button) failed\n"); return; }
  const int n = (int)f_alen(arr);
  static int listed = 0;
  float best = 1e9f; int best_i = -1;
  for (int i = 0; i < n && i < 64; i++) {
    void *comp = *(void **)((const char *)arr + 32 + 8 * i);
    if (!comp) continue;
    exc = NULL;
    Il2CppObject *tr = f_inv(m_tr, comp, NULL, &exc);
    if (!tr || exc) continue;
    exc = NULL;
    Il2CppObject *v3 = f_inv(m_pos, tr, NULL, &exc);
    if (!v3 || exc) continue;
    const float *wp = (const float *)((const char *)v3 + 16);
    float sc[2] = { wp[0], wp[1] };
    int converted = vec2_to_screen(dom, wp, sc);
    if (listed < 12) {
      listed++;
      void *ck = f_oclass((Il2CppObject *)comp);
      debugPrintf("[btn] #%d %s world=%.0f,%.0f screen=%s%.0f,%.0f\n", i,
                  (ck && f_cname) ? f_cname(ck) : "?",
                  (double)wp[0], (double)wp[1], converted ? "" : "raw:",
                  (double)sc[0], (double)sc[1]);
    }
    const float dx = sc[0] - sx, dy = sc[1] - sy;
    const float d = dx * dx + dy * dy;
    if (d < best) { best = d; best_i = i; }
  }
  if (best_i < 0) { debugPrintf("[btn] no Button positions resolved\n"); return; }
  void *target = *(void **)((const char *)arr + 32 + 8 * best_i);
  exc = NULL;
  Il2CppObject *ev = f_inv(m_onclick, target, NULL, &exc);
  if (exc || !ev) { debugPrintf("[btn] onClick null\n"); return; }
  void *evk = f_oclass(ev);
  const void *m_invoke = evk ? f_mfn(evk, "Invoke", 0) : NULL;
  if (!m_invoke) { debugPrintf("[btn] Invoke() missing on onClick\n"); return; }
  exc = NULL;
  f_inv(m_invoke, ev, NULL, &exc);
  const float dist = best > 0 ? (float)__builtin_sqrt((double)best) : 0.0f;
  debugPrintf("[btn] tap %.0f,%.0f -> Button#%d dist=%.0f %s\n",
              (double)sx, (double)sy, best_i, (double)dist, exc ? "THREW" : "OK");
  if (exc) {
    char buf[700];
    nx_exc_tostring(exc, buf, sizeof buf);
    debugPrintf("[btn] %s\n", buf[0] ? buf : "(no text)");
  }
  (void)click;
}

/* ---- Clickable field probe + UnityEvent invoke -----------------------------
 * The scene has exactly one AstroDX.UI.Clickable and one visible button (Library),
 * so that Clickable IS the button -- but calling OnPointerClick did nothing. uGUI
 * handlers commonly bail when PointerEventData.eligibleForClick is false, which is
 * what a hand-built event carries. Instead of faking more event state, fire the
 * action the component holds: enumerate its fields, and for every field whose
 * object is a UnityEvent, call Invoke() on it.
 */
void nx_click_event(float sx, float sy) {
  static int done = 0;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_alen)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  void *(*f_ctype)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_type");
  Il2CppObject *(*f_tobj)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  void *(*f_oclass)(Il2CppObject *) = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_get_class");
  const char *(*f_cname)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_name");
  const void *(*f_fields)(void *, void **) = (const void *(*)(void *, void **)) so_resolve_external("il2cpp_class_get_fields");
  const char *(*f_fname)(const void *) = (const char *(*)(const void *)) so_resolve_external("il2cpp_field_get_name");
  Il2CppObject *(*f_fobj)(const void *, void *) = (Il2CppObject *(*)(const void *, void *)) so_resolve_external("il2cpp_field_get_value_object");
  if (!f_dom || !f_mfn || !f_inv || !f_alen || !f_ctype || !f_tobj) return;
  void *dom = f_dom();
  if (!dom) return;
  void *click = find_class_any(dom, "AstroDX.UI", "Clickable");
  void *objs = find_class_any(dom, "UnityEngine", "Object");
  if (!click || !objs) return;
  const void *m_find = f_mfn(objs, "FindObjectsOfType", 1);
  if (!m_find) return;
  Il2CppObject *cto = f_tobj(f_ctype(click));
  if (!cto) return;
  void *a1[1] = { cto };
  void *exc = NULL;
  Il2CppObject *arr = f_inv(m_find, NULL, a1, &exc);
  const int n = (arr && !exc) ? (int)f_alen(arr) : 0;
  if (!done) { done = 1; debugPrintf("[clk] Clickable count = %d\n", n); }
  if (n <= 0) return;
  void *target = *(void **)((const char *)arr + 32);
  if (!target) return;
  if (!f_fields || !f_fname || !f_fobj) { debugPrintf("[clk] field introspection missing\n"); return; }
  /* field list, printed once */
  static int listed = 0;
  void *iter = NULL; const void *fi; int idx = 0;
  while ((fi = f_fields(click, &iter)) != NULL && idx < 24) {
    const char *fn = f_fname(fi);
    Il2CppObject *val = f_fobj(fi, target);
    const char *vn = "null";
    if (val) { void *vk = f_oclass(val); vn = (vk && f_cname) ? f_cname(vk) : "?"; }
    if (!listed) debugPrintf("[clk] field #%d %s = %s\n", idx, fn ? fn : "?", vn);
    if (val) {
      void *vk = f_oclass(val);
      const char *cn = (vk && f_cname) ? f_cname(vk) : NULL;
      if (cn && (strstr(cn, "UnityEvent") || strstr(cn, "Action") || strstr(cn, "Event"))) {
        const void *m_inv = f_mfn(vk, "Invoke", 0);
        if (m_inv) {
          void *e2 = NULL;
          f_inv(m_inv, val, NULL, &e2);
          debugPrintf("[clk] tap %.0f,%.0f -> %s.Invoke() %s\n",
                      (double)sx, (double)sy, cn, e2 ? "THREW" : "OK");
          if (e2) {
            char buf[700];
            nx_exc_tostring(e2, buf, sizeof buf);
            debugPrintf("[clk] %s\n", buf[0] ? buf : "(no text)");
          }
          listed = 1;
          return;
        }
      }
    }
    idx++;
  }
  listed = 1;
  debugPrintf("[clk] no invokable event field found on Clickable\n");
}

/* ---- scene object inventory ------------------------------------------------
 * The single Clickable has one field, "click", and it is NULL -- that component
 * has no action wired, so it is not the Library button. The button is therefore
 * some other component. Enumerate the scene's GameObjects and, for each, its
 * component class names: that names the click component type outright.
 */
void nx_dump_objects(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  int32_t (*f_alen)(Il2CppObject *) = (int32_t (*)(Il2CppObject *)) so_resolve_external("il2cpp_array_length");
  void *(*f_ctype)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_class_get_type");
  Il2CppObject *(*f_tobj)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  void *(*f_oclass)(Il2CppObject *) = (void *(*)(Il2CppObject *)) so_resolve_external("il2cpp_object_get_class");
  const char *(*f_cname)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_name");
  if (!f_dom || !f_mfn || !f_inv || !f_alen || !f_ctype || !f_tobj) {
    debugPrintf("[scene] introspection unavailable\n");
    return;
  }
  void *dom = f_dom();
  if (!dom) return;
  if (f_attach) f_attach(dom);
  void *go = find_class_any(dom, "UnityEngine", "GameObject");
  void *objs = find_class_any(dom, "UnityEngine", "Object");
  void *comp = find_class_any(dom, "UnityEngine", "Component");
  if (!go || !objs || !comp) { debugPrintf("[scene] types missing\n"); return; }
  const void *m_find = f_mfn(objs, "FindObjectsOfType", 1);
  const void *m_name = f_mfn(go, "get_name", 0);
  const void *m_comps = f_mfn(go, "GetComponents", 1);
  if (!m_find || !m_comps) { debugPrintf("[scene] API missing (name=%p comps=%p)\n",
                                          (void *)m_name, (void *)m_comps); return; }
  Il2CppObject *gto = f_tobj(f_ctype(go));
  void *a1[1] = { gto };
  void *exc = NULL;
  Il2CppObject *arr = f_inv(m_find, NULL, a1, &exc);
  if (exc || !arr) { debugPrintf("[scene] FindObjectsOfType(GameObject) failed\n"); return; }
  const int n = (int)f_alen(arr);
  debugPrintf("[scene] GameObjects = %d\n", n);
  Il2CppObject *cto = f_tobj(f_ctype(comp));
  void *ca[1] = { cto };
  for (int i = 0; i < n && i < 40; i++) {
    void *o = *(void **)((const char *)arr + 32 + 8 * i);
    if (!o) continue;
    char nm[64]; nm[0] = 0;
    if (m_name) {
      exc = NULL;
      Il2CppObject *s = f_inv(m_name, o, NULL, &exc);
      if (s && !exc) str_to_utf8(s, nm, sizeof nm);
    }
    exc = NULL;
    Il2CppObject *cs = f_inv(m_comps, o, ca, &exc);
    if (exc || !cs) { debugPrintf("[scene] %d \"%s\" (components unavailable)\n", i, nm); continue; }
    const int cn = (int)f_alen(cs);
    char line[400]; int off = snprintf(line, sizeof line, "[scene] %d \"%s\":", i, nm);
    for (int k = 0; k < cn && k < 8 && off < 330; k++) {
      void *c = *(void **)((const char *)cs + 32 + 8 * k);
      if (!c) continue;
      void *ck = f_oclass((Il2CppObject *)c);
      const char *cnm = (ck && f_cname) ? f_cname(ck) : "?";
      off += snprintf(line + off, sizeof line - (size_t)off, " %s", cnm ? cnm : "?");
    }
    debugPrintf("%s\n", line);
  }
}

/* ---- managed-throw capture via the __cxa_throw GOT slot ---------------------
 * Verification (read-only, done before writing this):
 *   __cxa_throw is DEFINED in libil2cpp at vaddr 0xf93c90, 128 bytes.
 *   .text contains ZERO direct "bl" to that address; instead the module has a
 *   JUMP_SLOT relocation at vaddr 0x22ff770 pointing at it, so every call goes
 *   bl plt -> ldr [got] -> br. Redirecting that ONE 8-byte GOT slot therefore
 *   intercepts every C++ throw in the module while the function itself stays
 *   byte-identical.
 *
 * Why this matters: the boot flow dies on a NullReferenceException whose managed
 * stack LunarConsole never receives (empty string), which has hidden the failing
 * method for a dozen builds. Exception.ToString() DOES render method names in this
 * build, so catching the object at throw time finally names it.
 *
 * Safety: the original pointer is preserved and tail-called; logging is guarded
 * against re-entry (a throw inside the logger must not recurse), reads are
 * bounds-checked, and output is deduped by type and capped.
 */
static void (*g_real_cxa_throw)(void *, void *, void (*)(void *)) = NULL;
static int g_in_throw_log = 0;

static const char *throw_klass_name(void *obj) {
  if (!obj || !nx_rd((uintptr_t)obj, 0x20)) return NULL;
  uintptr_t k = (*(uintptr_t *)obj) & ~(uintptr_t)1;
  if (!k || !nx_rd(k, 0x20)) return NULL;
  const char *n = *(const char *const *)(k + 0x10);
  if (!n || !nx_rd((uintptr_t)n, 1)) return NULL;
  for (int i = 0; i < 200; i++) {
    const unsigned char c = (unsigned char)n[i];
    if (!c) return i > 3 ? n : NULL;
    if (c < 32 || c > 126) return NULL;
  }
  return NULL;
}

/* Throw hook -- PURE MEMORY, NO MANAGED CALLS.
 *
 * The previous version called Exception.ToString() and built the method table from
 * inside the throw. That re-enters the runtime while an exception is in flight and
 * is the likely cause of the crash at libil2cpp+0xf29fdc (far=0x80004003=E_POINTER):
 * a write to the playlist manifest failed, our hook ran managed code during that
 * throw, and the runtime faulted on a second fault.
 *
 * So the hook now only reads memory: it records the exception pointer, the return
 * address, and any stack word that looks like a code pointer. Symbolizing and
 * ToString happen later, at a normal frame, where calling managed code is safe.
 */
#define THROW_SLOTS 8
#define THROW_FRAMES 24
static void *g_thr_ex[THROW_SLOTS];
static uintptr_t g_thr_addr[THROW_SLOTS][THROW_FRAMES];
static int g_thr_nf[THROW_SLOTS];
static int g_thr_n = 0;

void nx_throw_log(void *ex, void *tinfo, void (*dtor)(void *)) {
  (void)tinfo; (void)dtor;
  if (!g_in_throw_log && g_thr_n < THROW_SLOTS) {
    g_in_throw_log = 1;
    const int slot = g_thr_n++;
    /* The exception object is recorded with the type name read purely from memory. */
    void *mex = NULL;
    const char *name = throw_klass_name(ex);
    if (name) mex = ex;
    else if (ex && nx_rd((uintptr_t)ex, 8)) {
      void *inner = *(void **)ex;
      if (throw_klass_name(inner)) { name = throw_klass_name(inner); mex = inner; }
    }
    g_thr_ex[slot] = mex;
    /* Collect candidate return addresses: SP itself, and every stack word that
     * points into the il2cpp image. No table lookup here -- that needs managed code. */
    uintptr_t sp = 0;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    void *host = so_resolve_external("__cxa_throw");
    const uintptr_t base = host ? (uintptr_t)host - 0x0f93c90ull : 0;
    int nf = 0;
    g_thr_addr[slot][nf++] = (uintptr_t)__builtin_return_address(0);
    for (int i = 0; i < 768 && nf < THROW_FRAMES; i++) {
      const uintptr_t at = sp + (uintptr_t)i * 8;
      if (!nx_rd(at, 8)) break;
      const uintptr_t v = *(const uintptr_t *)at;
      if (base && v >= base && v < base + 0x1000000) g_thr_addr[slot][nf++] = v;
    }
    g_thr_nf[slot] = nf;
    debugPrintf("[throw] #%d %s (ex=%p frames=%d)\n", slot + 1,
                name ? name : "(unnamed)", mex, nf);
    g_in_throw_log = 0;
  }
  if (g_real_cxa_throw) g_real_cxa_throw(ex, tinfo, dtor);
}

/* Called from a normal frame: symbolize what the hook recorded and ask ToString for
 * the text. Safe here because no exception is in flight. */
void nx_throw_report(void) {
  if (g_thr_n <= 0) return;
  mtab_build();
  for (int s = 0; s < g_thr_n; s++) {
    debugPrintf("[rep] ---- throw #%d (ex=%p, %d candidate frames) ----\n",
                s + 1, g_thr_ex[s], g_thr_nf[s]);
    if (g_thr_ex[s]) {
      char buf[1500];
      nx_exc_tostring(g_thr_ex[s], buf, sizeof buf);
      debugPrintf("[rep] %s\n", buf[0] ? buf : "(no text)");
    }
    int shown = 0;
    for (int i = 0; i < g_thr_nf[s] && shown < 12; i++) {
      char nm[220];
      if (!sym_name(g_thr_addr[s][i], nm, sizeof nm)) continue;
      shown++;
      debugPrintf("[rep]   %s\n", nm);
    }
    if (!shown) debugPrintf("[rep]   (no method match)\n");
  }
  debugPrintf("[rep] ---- end ----\n");
}

/* Install the GOT redirect. Verify-first: the slot must currently hold the real
 * function, otherwise nothing is written. */
void nx_hook_cxa_throw(void) {
  const uintptr_t OFF_FUNC = 0x11d9298ull;   /* __cxa_throw body (6000.3.18f1 / 2.2.0.0023) */
  const uintptr_t OFF_GOT  = 0x279ebc8ull;   /* JUMP_SLOT for __cxa_throw */
  void *real = so_resolve_external("__cxa_throw");
  if (!real) { debugPrintf("[throw] __cxa_throw export not found\n"); return; }
  void **slot = (void **)((char *)real - OFF_FUNC + OFF_GOT);
  if (!nx_rd((uintptr_t)slot, 8)) {
    debugPrintf("[throw] GOT slot not readable (%p)\n", (void *)slot);
    return;
  }
  if (*slot != real) {
    debugPrintf("[throw] GOT slot holds %p, expected %p -- NOT patched\n",
                *slot, real);
    return;
  }
  g_real_cxa_throw = (void (*)(void *, void *, void (*)(void *)))real;
  void *hook = (void *)&nx_throw_log;
  so_patch_code(slot, &hook, sizeof hook);
  if (*slot == hook)
    debugPrintf("[throw] hooked __cxa_throw via GOT %p (real %p)\n", (void *)slot, real);
  else
    debugPrintf("[throw] patch did not take (slot=%p)\n", *slot);
}

/* ---- throw-site symbolizer -------------------------------------------------
 * The captured NullReferenceException carries NO managed frames at all: its
 * ToString is only
 *     System.NullReferenceException: Object reference not set to an instance of an object.
 * so the stack was never recorded by this build. What we DO have is the moment of
 * the throw: the hook is entered with LR still holding the return address inside
 * the generated code that performed the throw. Symbolizing that address against
 * il2cpp's method table (MethodInfo.methodPointer, first field) names the exact
 * managed method -- which is the one fact this investigation still lacks.
 *
 * The table is built once, lazily, on the first throw, and is capped so a huge
 * BCL cannot blow the budget.
 */
#define MTAB_MAX 300000
typedef struct { void *code; const char *ns; const char *cls; const char *m; } mtab_entry;
static mtab_entry g_mtab[MTAB_MAX];
static int g_mcount = 0;
static int g_mtab_built = 0;

static void mtab_build(void) {
  if (g_mtab_built) return;
  g_mtab_built = 1;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_asms)(void *, unsigned *) = (void *(*)(void *, unsigned *)) so_resolve_external("il2cpp_domain_get_assemblies");
  void *(*f_img)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  size_t (*f_cc)(const void *) = (size_t (*)(const void *)) so_resolve_external("il2cpp_image_get_class_count");
  void *(*f_cg)(const void *, size_t) = (void *(*)(const void *, size_t)) so_resolve_external("il2cpp_image_get_class");
  const void *(*f_mets)(void *, void **) = (const void *(*)(void *, void **)) so_resolve_external("il2cpp_class_get_methods");
  const char *(*f_cn)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_name");
  const char *(*f_ns)(void *) = (const char *(*)(void *)) so_resolve_external("il2cpp_class_get_namespace");
  const char *(*f_mn)(const void *) = (const char *(*)(const void *)) so_resolve_external("il2cpp_method_get_name");
  const char *(*f_inm)(const void *) = (const char *(*)(const void *)) so_resolve_external("il2cpp_image_get_name");
  if (!f_dom || !f_asms || !f_img || !f_cc || !f_cg || !f_mets || !f_cn || !f_mn) return;
  void *dom = f_dom();
  if (!dom) return;
  unsigned na = 0;
  const void *const *asms = f_asms(dom, &na);
  for (unsigned a = 0; a < na && g_mcount < MTAB_MAX; a++) {
    const void *img = f_img(asms[a]);
    if (!img) continue;
    /* Only the game's own code: an unfiltered table fills with BCL methods and
     * the interesting entries get truncated away (that is exactly what happened
     * at the previous 48000 cap). */
    const char *iname = f_inm ? f_inm(img) : NULL;
    if (!iname) continue;
    /* full table: the throwing method may be a Unity method reached from game code */
    const size_t nc = f_cc(img);
    for (size_t ci = 0; ci < nc && g_mcount < MTAB_MAX; ci++) {
      void *k = f_cg(img, ci);
      if (!k) continue;
      void *iter = NULL; const void *mi;
      while ((mi = f_mets(k, &iter)) != NULL && g_mcount < MTAB_MAX) {
        void *code = *(void *const *)mi;             /* MethodInfo.methodPointer */
        if (!code) continue;
        g_mtab[g_mcount].code = code;
        g_mtab[g_mcount].ns  = f_ns ? f_ns(k) : NULL;
        g_mtab[g_mcount].cls = f_cn(k);
        g_mtab[g_mcount].m   = f_mn(mi);
        g_mcount++;
      }
    }
  }
  debugPrintf("[sym] method table: %d entries\n", g_mcount);
}

static void sym_print(uintptr_t addr, int frame) {
  const mtab_entry *best = NULL;
  uintptr_t bestd = (uintptr_t)-1;
  for (int i = 0; i < g_mcount; i++) {
    const uintptr_t c = (uintptr_t)g_mtab[i].code;
    if (c <= addr && addr - c < 0x40000 && addr - c < bestd) { bestd = addr - c; best = &g_mtab[i]; }
  }
  if (!best) { debugPrintf("[sym] #%d 0x%lx  (no method match)\n", frame, (unsigned long)addr); return; }
  debugPrintf("[sym] #%d 0x%lx  %s%s%s::%s+0x%lx\n", frame, (unsigned long)addr,
              best->ns && *best->ns ? best->ns : "", best->ns && *best->ns ? "." : "",
              best->cls ? best->cls : "?", best->m ? best->m : "?",
              (unsigned long)bestd);
}

void nx_throw_symbolize(void) {
  mtab_build();
  const uintptr_t lr = (uintptr_t)__builtin_return_address(0);
  debugPrintf("[sym] ---- throw site ----\n");
  sym_print(lr, 0);
  /* Frame-pointer walk: validated page by page, bounded, and never fatal. */
  uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
  for (int i = 1; i < 10 && fp; i++) {
    if (!nx_rd((uintptr_t)fp, sizeof(uintptr_t) * 2)) break;
    const uintptr_t next = fp[0];
    const uintptr_t ret  = fp[1];
    if (!ret) break;
    sym_print(ret, i);
    if (next <= (uintptr_t)fp) break;
    fp = (uintptr_t *)next;
  }
  debugPrintf("[sym] ---- end ----\n");
}

/* Fallback naming for frames that match no managed method: report them relative
 * to libil2cpp's base (derived from the __cxa_throw export), so a frame that is
 * runtime glue can be told apart from a frame we simply did not map. */
void nx_throw_symbolize2(void) {
  mtab_build();
  void *host = so_resolve_external("__cxa_throw");
  const uintptr_t il2cpp_base = host ? (uintptr_t)host - 0x0f93c90ull : 0;
  debugPrintf("[sym2] table=%d il2cpp_base=0x%lx\n", g_mcount, (unsigned long)il2cpp_base);
  uintptr_t fr[12]; int nf = 0;
  fr[nf++] = (uintptr_t)__builtin_return_address(0);
  uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
  for (int i = 1; i < 11 && fp && nf < 12; i++) {
    if (!nx_rd((uintptr_t)fp, sizeof(uintptr_t) * 2)) break;
    const uintptr_t next = fp[0], ret = fp[1];
    if (!ret) break;
    fr[nf++] = ret;
    if (next <= (uintptr_t)fp) break;
    fp = (uintptr_t *)next;
  }
  for (int i = 0; i < nf; i++) {
    const uintptr_t a = fr[i];
    const mtab_entry *best = NULL; uintptr_t bestd = (uintptr_t)-1;
    for (int k = 0; k < g_mcount; k++) {
      const uintptr_t c = (uintptr_t)g_mtab[k].code;
      if (c <= a && a - c < 0x40000 && a - c < bestd) { bestd = a - c; best = &g_mtab[k]; }
    }
    if (best) {
      debugPrintf("[sym2] #%d 0x%lx  %s%s%s::%s+0x%lx\n", i, (unsigned long)a,
                  best->ns && *best->ns ? best->ns : "", best->ns && *best->ns ? "." : "",
                  best->cls ? best->cls : "?", best->m ? best->m : "?",
                  (unsigned long)bestd);
    } else if (il2cpp_base && a >= il2cpp_base && a < il2cpp_base + 0x1000000) {
      debugPrintf("[sym2] #%d 0x%lx  libil2cpp+0x%lx (runtime, unlabeled)\n", i,
                  (unsigned long)a, (unsigned long)(a - il2cpp_base));
    } else {
      debugPrintf("[sym2] #%d 0x%lx  (outside game code)\n", i, (unsigned long)a);
    }
  }
}

/* ---- stack scan (no unwinder needed) ---------------------------------------
 * Frame-pointer walking dies after two frames: il2cpp generated code does not
 * keep a usable x29 chain, so the previous attempt stopped at the runtime helper
 * and then read garbage (0x20009b8f). What DOES work without any unwind info is
 * scanning the raw stack above SP for words that point into a known method body:
 * every live call frame has its return address sitting in its own stack slot, so
 * a linear scan finds the whole managed chain by construction.
 *
 * The table is sorted once for binary search, so a scan is cheap even at ~80k
 * method entries.
 */
static int mtab_cmp(const void *a, const void *b) {
  const mtab_entry *x = a, *y = b;
  if ((uintptr_t)x->code < (uintptr_t)y->code) return -1;
  if ((uintptr_t)x->code > (uintptr_t)y->code) return 1;
  return 0;
}
static int mtab_sorted = 0;

static const mtab_entry *mtab_lookup(uintptr_t addr, uintptr_t *out_off) {
  if (!mtab_sorted && g_mcount > 0) {
    qsort(g_mtab, (size_t)g_mcount, sizeof g_mtab[0], mtab_cmp);
    mtab_sorted = 1;
  }
  int lo = 0, hi = g_mcount - 1, best = -1;
  while (lo <= hi) {
    const int mid = (lo + hi) / 2;
    if ((uintptr_t)g_mtab[mid].code <= addr) { best = mid; lo = mid + 1; }
    else hi = mid - 1;
  }
  if (best < 0) return NULL;
  const uintptr_t d = addr - (uintptr_t)g_mtab[best].code;
  if (d >= 0x40000) return NULL;
  if (out_off) *out_off = d;
  return &g_mtab[best];
}

void nx_throw_stackscan(void) {
  mtab_build();
  if (!mtab_sorted && g_mcount > 0) {
    qsort(g_mtab, (size_t)g_mcount, sizeof g_mtab[0], mtab_cmp);
    mtab_sorted = 1;
  }
  uintptr_t sp = 0;
  __asm__ volatile("mov %0, sp" : "=r"(sp));
  debugPrintf("[scan] ---- stack scan from sp=0x%lx ----\n", (unsigned long)sp);
  static uintptr_t seen[24]; int nseen = 0;
  for (int i = 0; i < 3072 && nseen < 24; i++) {
    const uintptr_t slot = sp + (uintptr_t)i * 8;
    if (!nx_rd(slot, 8)) break;
    const uintptr_t v = *(const uintptr_t *)slot;
    if (v < 0x1000) continue;
    uintptr_t off = 0;
    const mtab_entry *e = mtab_lookup(v, &off);
    if (!e) continue;
    int dup = 0;
    for (int k = 0; k < nseen; k++) if (seen[k] == v) { dup = 1; break; }
    if (dup) continue;
    seen[nseen++] = v;
    debugPrintf("[scan] sp+0x%05x  0x%lx  %s%s%s::%s+0x%lx\n",
                (unsigned)(i * 8), (unsigned long)v,
                e->ns && *e->ns ? e->ns : "", e->ns && *e->ns ? "." : "",
                e->cls ? e->cls : "?", e->m ? e->m : "?", (unsigned long)off);
  }
  if (!nseen) debugPrintf("[scan] (no game method found on the stack)\n");
  debugPrintf("[scan] ---- end ----\n");
}

/* ---- playlist schema + empty-manifest recovery -----------------------------
 * The collections trace settled the file question: stat() succeeds and open()
 * returns a real fd, so access is fine -- but the file on the card is 0 bytes, and
 * Playlist.LoadFromManifestPath parses that empty text into a null object and
 * throws. Two things are needed in one go:
 *   1) the Playlist/DataLibrary field names, which ARE the JSON keys, so a valid
 *      manifest can be written instead of guessing; and
 *   2) removal of an empty manifest so the game's install step re-creates it
 *      rather than parsing a corrupt one.
 */
void nx_dump_playlist_fields(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  void *(*f_dom)(void) = (void *(*)(void)) so_resolve_external("il2cpp_domain_get");
  void *(*f_attach)(void *) = (void *(*)(void *)) so_resolve_external("il2cpp_thread_attach");
  void *(*f_asm_open)(void *, const char *) = (void *(*)(void *, const char *)) so_resolve_external("il2cpp_domain_assembly_open");
  void *(*f_asm_img)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_assembly_get_image");
  void *(*f_cfn)(const void *, const char *, const char *) =
      (void *(*)(const void *, const char *, const char *)) so_resolve_external("il2cpp_class_from_name");
  const void *(*f_fields)(void *, void **) = (const void *(*)(void *, void **)) so_resolve_external("il2cpp_class_get_fields");
  const char *(*f_fname)(const void *) = (const char *(*)(const void *)) so_resolve_external("il2cpp_field_get_name");
  void *(*f_ftype)(const void *) = (void *(*)(const void *)) so_resolve_external("il2cpp_field_get_type");
  Il2CppObject *(*f_tobj)(const void *) = (Il2CppObject *(*)(const void *)) so_resolve_external("il2cpp_type_get_object");
  const void *(*f_mfn)(void *, const char *, int) =
      (const void *(*)(void *, const char *, int)) so_resolve_external("il2cpp_class_get_method_from_name");
  Il2CppObject *(*f_inv)(const void *, void *, void **, void **) =
      (Il2CppObject *(*)(const void *, void *, void **, void **)) so_resolve_external("il2cpp_runtime_invoke");
  if (!f_dom || !f_asm_open || !f_cfn || !f_fields || !f_fname) {
    debugPrintf("[pl] introspection unavailable\n");
    return;
  }
  void *dom = f_dom();
  if (!dom) return;
  if (f_attach) f_attach(dom);
  void *a = f_asm_open(dom, "AstroDX.Runtime");
  const void *img = a ? f_asm_img(a) : NULL;
  if (!img) { debugPrintf("[pl] AstroDX.Runtime missing\n"); return; }
  struct { const char *ns, *cls; } want[2] = {
    { "AstroDX.Cache", "Playlist" },
    { "AstroDX.Cache", "DataLibrary" },
  };
  for (int w = 0; w < 2; w++) {
    void *k = f_cfn(img, want[w].ns, want[w].cls);
    if (!k) { debugPrintf("[pl] %s.%s not found\n", want[w].ns, want[w].cls); continue; }
    void *iter = NULL; const void *fi; int n = 0;
    while ((fi = f_fields(k, &iter)) != NULL && n < 40) {
      n++;
      const char *fn = f_fname(fi);
      const char *tn = "?";
      if (f_ftype && f_tobj) {
        void *ft = f_ftype(fi);
        Il2CppObject *to = ft ? f_tobj(ft) : NULL;
        if (to && f_mfn) {
          const void *m_name = f_mfn(find_class_any(dom, "System", "Type"), "get_Name", 0);
          if (m_name) {
            void *e2 = NULL;
            Il2CppObject *s = f_inv(m_name, to, NULL, &e2);
            if (s && !e2) { static char nb[128]; str_to_utf8(s, nb, sizeof nb); tn = nb; }
          }
        }
      }
      debugPrintf("[pl] %s.%s : %s\n", want[w].cls, fn ? fn : "?", tn);
    }
    debugPrintf("[pl] %s fields listed: %d\n", want[w].cls, n);
  }
}

/* Remove an empty (0-byte) manifest so the install step re-creates it instead of
 * feeding the parser corrupt text. Runs once, very early. */
void nx_fix_empty_manifest(void) {
  const char *p = "sdmc:/switch/astrodx2022/collections/_favourites/manifest.json";
  FILE *f = fopen(p, "rb");
  if (!f) { debugPrintf("[pl] manifest absent (ok)\n"); return; }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fclose(f);
  debugPrintf("[pl] manifest size = %ld\n", sz);
  if (sz == 0) {
    const int r = unlink(p);
    debugPrintf("[pl] empty manifest removed -> %d\n", r);
  }
}

/* Format "Ns.Class::Method+0xN" for a code address. Returns 0 when the address is
 * not inside any known method body. */
static int sym_name(uintptr_t addr, char *out, int cap) {
  if (g_mcount <= 0) return 0;
  if (!mtab_sorted) {
    qsort(g_mtab, (size_t)g_mcount, sizeof g_mtab[0], mtab_cmp);
    mtab_sorted = 1;
  }
  int lo = 0, hi = g_mcount - 1, best = -1;
  while (lo <= hi) {
    const int mid = (lo + hi) / 2;
    if ((uintptr_t)g_mtab[mid].code <= addr) { best = mid; lo = mid + 1; }
    else hi = mid - 1;
  }
  if (best < 0) return 0;
  const uintptr_t off = addr - (uintptr_t)g_mtab[best].code;
  if (off >= 0x40000) return 0;
  snprintf(out, (size_t)cap, "%s%s%s::%s+0x%lx",
           g_mtab[best].ns && *g_mtab[best].ns ? g_mtab[best].ns : "",
           g_mtab[best].ns && *g_mtab[best].ns ? "." : "",
           g_mtab[best].cls ? g_mtab[best].cls : "?",
           g_mtab[best].m ? g_mtab[best].m : "?", (unsigned long)off);
  return 1;
}
