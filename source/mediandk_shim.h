#ifndef MEDIANDK_SHIM_H
#define MEDIANDK_SHIM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

typedef struct NxMediaFormat     NxMediaFormat;
typedef struct NxMediaDataSource NxMediaDataSource;
typedef struct NxMediaExtractor  NxMediaExtractor;
typedef struct NxMediaCodec      NxMediaCodec;

/* Exact Android NDK 64-bit AMediaCodecBufferInfo layout (24 bytes). */
typedef struct {
  int32_t  offset;
  int32_t  size;
  int64_t  presentationTimeUs;
  uint32_t flags;
} NxMediaCodecBufferInfo;

/* AMediaFormat */
int  nx_AMediaFormat_delete(NxMediaFormat *fmt);
bool nx_AMediaFormat_getFloat(NxMediaFormat *fmt, const char *name, float *out);
bool nx_AMediaFormat_getInt32(NxMediaFormat *fmt, const char *name, int32_t *out);
bool nx_AMediaFormat_getInt64(NxMediaFormat *fmt, const char *name, int64_t *out);
bool nx_AMediaFormat_getString(NxMediaFormat *fmt, const char *name, const char **out);
void nx_AMediaFormat_setInt32(NxMediaFormat *fmt, const char *name, int32_t value);

/* AMediaDataSource */
NxMediaDataSource *nx_AMediaDataSource_new(void);
void nx_AMediaDataSource_delete(NxMediaDataSource *src);
void nx_AMediaDataSource_setUserdata(NxMediaDataSource *src, void *userdata);
void nx_AMediaDataSource_setReadAt(NxMediaDataSource *src,
                                   ssize_t (*cb)(void *, off_t, void *, size_t));
void nx_AMediaDataSource_setGetSize(NxMediaDataSource *src,
                                    ssize_t (*cb)(void *));
void nx_AMediaDataSource_setClose(NxMediaDataSource *src,
                                  void (*cb)(void *));

/* AMediaExtractor */
NxMediaExtractor *nx_AMediaExtractor_new(void);
int     nx_AMediaExtractor_delete(NxMediaExtractor *ex);
int     nx_AMediaExtractor_setDataSource(NxMediaExtractor *ex, const char *location);
int     nx_AMediaExtractor_setDataSourceFd(NxMediaExtractor *ex, int fd, off_t offset, off_t length);
int     nx_AMediaExtractor_setDataSourceCustom(NxMediaExtractor *ex, NxMediaDataSource *src);
size_t  nx_AMediaExtractor_getTrackCount(NxMediaExtractor *ex);
NxMediaFormat *nx_AMediaExtractor_getTrackFormat(NxMediaExtractor *ex, size_t idx);
int     nx_AMediaExtractor_selectTrack(NxMediaExtractor *ex, size_t idx);
ssize_t nx_AMediaExtractor_readSampleData(NxMediaExtractor *ex, uint8_t *buf, size_t capacity);
int     nx_AMediaExtractor_getSampleTrackIndex(NxMediaExtractor *ex);
int64_t nx_AMediaExtractor_getSampleTime(NxMediaExtractor *ex);
bool    nx_AMediaExtractor_advance(NxMediaExtractor *ex);
int     nx_AMediaExtractor_seekTo(NxMediaExtractor *ex, int64_t seekPosUs, int mode);

/* AMediaCodec */
NxMediaCodec *nx_AMediaCodec_createDecoderByType(const char *mime_type);
int     nx_AMediaCodec_delete(NxMediaCodec *codec);
int     nx_AMediaCodec_configure(NxMediaCodec *codec, const NxMediaFormat *format,
                                 void *surface, void *crypto, uint32_t flags);
int     nx_AMediaCodec_setOutputSurface(NxMediaCodec *codec, void *surface);
int     nx_AMediaCodec_start(NxMediaCodec *codec);
int     nx_AMediaCodec_stop(NxMediaCodec *codec);
int     nx_AMediaCodec_flush(NxMediaCodec *codec);
ssize_t nx_AMediaCodec_dequeueInputBuffer(NxMediaCodec *codec, int64_t timeoutUs);
uint8_t *nx_AMediaCodec_getInputBuffer(NxMediaCodec *codec, size_t idx, size_t *out_size);
int     nx_AMediaCodec_queueInputBuffer(NxMediaCodec *codec, size_t idx, off_t offset,
                                        size_t size, uint64_t time, uint32_t flags);
ssize_t nx_AMediaCodec_dequeueOutputBuffer(NxMediaCodec *codec, NxMediaCodecBufferInfo *info,
                                           int64_t timeoutUs);
uint8_t *nx_AMediaCodec_getOutputBuffer(NxMediaCodec *codec, size_t idx, size_t *out_size);
NxMediaFormat *nx_AMediaCodec_getOutputFormat(NxMediaCodec *codec);
int     nx_AMediaCodec_releaseOutputBuffer(NxMediaCodec *codec, size_t idx, bool render);

#endif /* MEDIANDK_SHIM_H */
