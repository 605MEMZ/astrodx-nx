/* ndk_stubs.c -- no-op bodies for the NDK functions imports.c registers that
 * cr3_nx's dropped android_native.c / text2bitmap.c used to define.
 *
 * ZOOKEEPER DX (Unity IL2CPP) never calls these: it loads assets through the
 * Java AssetManager (handled in unity_jni.c) and feeds input via JNI
 * nativeInjectEvent (unity_input.c), not the AInputQueue/AMotionEvent NDK path.
 * They exist only so the imports.c table links. Signatures match the extern
 * declarations in imports.c exactly.
 */

#include <stdint.h>
#include <stddef.h>

/* AInputQueue / AInputEvent / AMotionEvent / AKeyEvent */
void    AInputQueue_attachLooper(void *a, void *b, int c, void *d, void *e) { (void)a;(void)b;(void)c;(void)d;(void)e; }
void    AInputQueue_detachLooper(void *a) { (void)a; }
int32_t AInputQueue_getEvent(void *a, void **b) { (void)a;(void)b; return -1; }   /* no events */
int32_t AInputQueue_preDispatchEvent(void *a, void *b) { (void)a;(void)b; return 0; }
void    AInputQueue_finishEvent(void *a, void *b, int c) { (void)a;(void)b;(void)c; }
int32_t AInputEvent_getType(const void *a) { (void)a; return 0; }
int32_t AMotionEvent_getAction(const void *a) { (void)a; return 0; }
size_t  AMotionEvent_getPointerCount(const void *a) { (void)a; return 0; }
int32_t AMotionEvent_getPointerId(const void *a, size_t b) { (void)a;(void)b; return 0; }
float   AMotionEvent_getX(const void *a, size_t b) { (void)a;(void)b; return 0.0f; }
float   AMotionEvent_getY(const void *a, size_t b) { (void)a;(void)b; return 0.0f; }
int32_t AKeyEvent_getKeyCode(const void *a) { (void)a; return 0; }
int32_t AKeyEvent_getFlags(const void *a) { (void)a; return 0; }
int32_t AKeyEvent_getRepeatCount(const void *a) { (void)a; return 0; }

/* AConfiguration */
void *AConfiguration_new(void) { return NULL; }
void  AConfiguration_fromAssetManager(void *a, void *b) { (void)a;(void)b; }
void  AConfiguration_getLanguage(void *a, char *out) { (void)a; if (out) { out[0]='e'; out[1]='n'; } }
void  AConfiguration_getCountry(void *a, char *out) { (void)a; if (out) { out[0]='U'; out[1]='S'; } }
void  AConfiguration_delete(void *a) { (void)a; }

/* AAsset -- the NDK asset path, implemented for real.
 *
 * This was a stub returning NULL on the assumption that the engine only reads
 * through the Java AssetManager. The file-access trace disproved it: with the
 * Java path working (boot.config loads) the engine still never opened
 * globalgamemanagers / level0 / sharedassets* at all -- it goes idle BEFORE
 * loading the first scene. Unity's data-file loading needs the native manager,
 * and we were handing it NULL.
 *
 * Files are served from <data root>/assets, where the APK's assets/ tree lives on
 * this install, with a fallback to the data root itself. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"

typedef struct { FILE *f; long size; void *buf; } NxAsset;

void *AAssetManager_fromJava(void *a, void *b) {
  (void)a; (void)b;
  static int logged = 0;
  if (!logged) { logged = 1; extern int debugPrintf(char *, ...);
    debugPrintf("[asset] AAssetManager_fromJava -> live manager (NDK path enabled)\n"); }
  return (void *)0x1;              /* opaque, non-NULL: "an asset manager exists" */
}

void *AAssetManager_open(void *mgr, const char *path, int mode) {
  (void)mgr; (void)mode;
  extern int debugPrintf(char *, ...);
  if (!path) return NULL;
  char p[1024];
  FILE *f;
  snprintf(p, sizeof p, "%s/assets/%s", DATA_ROOT, path);
  f = fopen(p, "rb");
  if (!f) { snprintf(p, sizeof p, "%s/%s", DATA_ROOT, path); f = fopen(p, "rb"); }
  if (!f) { debugPrintf("[asset] open(%s) -> NOT FOUND\n", path); return NULL; }
  NxAsset *as = calloc(1, sizeof *as);
  if (!as) { fclose(f); return NULL; }
  as->f = f;
  fseek(f, 0, SEEK_END); as->size = ftell(f); fseek(f, 0, SEEK_SET);
  debugPrintf("[asset] open(%s) -> %ld bytes\n", path, as->size);
  return as;
}

const void *AAsset_getBuffer(void *h) {
  NxAsset *as = h;
  if (!as || !as->f) return NULL;
  if (as->buf) return as->buf;
  long n = as->size > 0 ? as->size : 1;
  as->buf = malloc((size_t)n);
  if (!as->buf) return NULL;
  fseek(as->f, 0, SEEK_SET);
  if (fread(as->buf, 1, (size_t)as->size, as->f) != (size_t)as->size) { /* short is fine */ }
  return as->buf;
}

int64_t AAsset_getLength(void *h) { NxAsset *as = h; return as ? (int64_t)as->size : 0; }

int AAsset_read(void *h, void *buf, size_t n) {
  NxAsset *as = h;
  if (!as || !as->f) return -1;
  return (int)fread(buf, 1, n, as->f);
}

int64_t AAsset_seek(void *h, int64_t off, int whence) {
  NxAsset *as = h;
  if (!as || !as->f) return -1;
  if (fseek(as->f, (long)off, whence) != 0) return -1;
  return (int64_t)ftell(as->f);
}

int64_t AAsset_getRemainingLength(void *h) {
  NxAsset *as = h;
  if (!as || !as->f) return 0;
  return (int64_t)(as->size - ftell(as->f));
}

void AAsset_close(void *h) {
  NxAsset *as = h;
  if (!as) return;
  if (as->f) fclose(as->f);
  free(as->buf);
  free(as);
}

/* AndroidBitmap (engine dynamic-text path; unused) */
int AndroidBitmap_getInfo(void *a, void *b, void *c) { (void)a;(void)b;(void)c; return -1; }
int AndroidBitmap_lockPixels(void *a, void *b, void **c) { (void)a;(void)b;(void)c; return -1; }
int AndroidBitmap_unlockPixels(void *a, void *b) { (void)a;(void)b; return 0; }
