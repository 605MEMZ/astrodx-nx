/* mediandk_shim.c -- FFmpeg-backed Android MediaNDK shim for Unity VideoPlayer.
 *
 * Implements the 39 AMediaExtractor / AMediaCodec / AMediaFormat / AMediaDataSource
 * functions imported by Unity 2022.3's libunity.so. Paired with the 1-instruction
 * VideoMediaMemoryOutput patch (libunity+0x914198 -> outputMode=1) and the
 * COLOR_FormatYUV420Planar (19) JNI constant in jni_fake.c, Unity decodes MP4 PVs
 * into planar I420 frames and renders them via standard GLES Y/U/V textures.
 */
#include "mediandk_shim.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <switch.h>

extern const char *fdpath_get(int fd);  /* libc_shim.c */

#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavutil/channel_layout.h>

#include "util.h"

#define AMEDIA_OK                        0
#define AMEDIA_ERROR_UNKNOWN             (-10000)
#define AMEDIA_ERROR_MALFORMED           (-10007)
#define AMEDIA_ERROR_UNSUPPORTED         (-1010)
#define AMEDIA_ERROR_INVALID_PARAMETER   (-10004)

#define AMEDIACODEC_INFO_TRY_AGAIN_LATER        (-1)
#define AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED  (-2)
#define AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED (-3)
#define AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM   4

#define COLOR_FORMAT_YUV420_PLANAR 19
#define COLOR_STANDARD_BT709       1
#define COLOR_RANGE_LIMITED        2

/* Bitmask for NxMediaFormat presence flags */
enum {
  FMT_HAS_MIME          = 1u << 0,
  FMT_HAS_LANGUAGE      = 1u << 1,
  FMT_HAS_WIDTH         = 1u << 2,
  FMT_HAS_HEIGHT        = 1u << 3,
  FMT_HAS_STRIDE        = 1u << 4,
  FMT_HAS_SLICE_HEIGHT  = 1u << 5,
  FMT_HAS_COLOR_FORMAT  = 1u << 6,
  FMT_HAS_COLOR_STD     = 1u << 7,
  FMT_HAS_COLOR_RANGE   = 1u << 8,
  FMT_HAS_ROTATION      = 1u << 9,
  FMT_HAS_CHANNELS      = 1u << 10,
  FMT_HAS_SAMPLE_RATE   = 1u << 11,
  FMT_HAS_ENCODER_DELAY = 1u << 12,
  FMT_HAS_FRAME_RATE    = 1u << 13,
  FMT_HAS_DURATION      = 1u << 14,
};

struct NxMediaFormat {
  uint32_t has_mask;
  char     mime[64];
  char     language[16];
  int32_t  width;
  int32_t  height;
  int32_t  stride;
  int32_t  slice_height;
  int32_t  color_format;
  int32_t  color_standard;
  int32_t  color_range;
  int32_t  rotation;
  int32_t  channel_count;
  int32_t  sample_rate;
  int32_t  encoder_delay;
  float    frame_rate;
  int64_t  duration_us;
  AVCodecParameters *codecpar;
};

struct NxMediaDataSource {
  void *userdata;
  ssize_t (*readAt)(void *userdata, off_t offset, void *buffer, size_t size);
  ssize_t (*getSize)(void *userdata);
  void    (*close)(void *userdata);
};

struct NxMediaExtractor {
  AVFormatContext   *fmt_ctx;
  AVIOContext       *avio_ctx;
  int                src_fd;
  int                owns_fd;
  int64_t            fd_base;
  int64_t            fd_len;
  int64_t            fd_pos;
  Mutex              fd_lock;
  NxMediaDataSource *custom_src;
  int64_t            custom_pos;
  uint64_t           selected_mask;
  AVPacket          *cur_pkt;
  int                has_pkt;
};

#define NX_IN_BUFS   4
#define NX_OUT_BUFS  4
#define NX_IN_CAP    (1024 * 1024)

typedef struct {
  uint8_t *data;
  size_t   cap;
  int      in_use;
} CodecSlot;

struct NxMediaCodec {
  char               mime[64];
  int                is_video;
  AVCodecContext    *dec;
  AVFrame           *frame;
  AVFrame           *stashed_frame;
  int                has_stashed;
  AVPacket          *pending_pkt;
  int                has_pending_pkt;
  struct SwsContext *sws;
  int                sws_src_w, sws_src_h, sws_src_fmt;
  int                sws_dst_w, sws_dst_h;
  struct SwrContext *swr;
  int                swr_rate, swr_ch, swr_fmt;
  CodecSlot          in_bufs[NX_IN_BUFS];
  CodecSlot          out_bufs[NX_OUT_BUFS];
  int                out_w;
  int                out_h;
  int                out_sample_rate;
  int                out_channels;
  int                format_changed_sent;
  int                eos_queued;
  int                eos_sent;
  int64_t            last_pts;
  int                frames_decoded;
};

/* ============================================================================
 * Helpers
 * ========================================================================== */

static int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* Strip file:// prefix and percent-decode UTF-8 paths (e.g. Chinese folder names). */
static void decode_file_uri(const char *in, char *out, size_t out_sz) {
  if (!in || !out || out_sz == 0) return;
  int is_uri = 0;
  if (strncmp(in, "file://", 7) == 0) {
    in += 7;
    is_uri = 1;
  }
  size_t j = 0;
  for (size_t i = 0; in[i] && j + 1 < out_sz; i++) {
    if (is_uri && in[i] == '%' && in[i + 1] && in[i + 2]) {
      int hi = hex_val(in[i + 1]);
      int lo = hex_val(in[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out[j++] = (char)((hi << 4) | lo);
        i += 2;
        continue;
      }
    }
    out[j++] = in[i];
  }
  out[j] = '\0';
}

static const char *codec_id_to_mime(enum AVCodecID id, enum AVMediaType type) {
  switch (id) {
    case AV_CODEC_ID_H264:   return "video/avc";
    case AV_CODEC_ID_HEVC:   return "video/hevc";
    case AV_CODEC_ID_VP8:    return "video/x-vnd.on2.vp8";
    case AV_CODEC_ID_VP9:    return "video/x-vnd.on2.vp9";
    case AV_CODEC_ID_AV1:    return "video/av01";
    case AV_CODEC_ID_MPEG4:  return "video/mp4v-es";
    case AV_CODEC_ID_H263:   return "video/3gpp";
    case AV_CODEC_ID_AAC:    return "audio/mp4a-latm";
    case AV_CODEC_ID_MP3:    return "audio/mpeg";
    case AV_CODEC_ID_VORBIS: return "audio/vorbis";
    case AV_CODEC_ID_OPUS:   return "audio/opus";
    case AV_CODEC_ID_FLAC:   return "audio/flac";
    case AV_CODEC_ID_PCM_S16LE:
    case AV_CODEC_ID_PCM_S16BE: return "audio/raw";
    default:
      if (type == AVMEDIA_TYPE_VIDEO) return "video/avc";
      if (type == AVMEDIA_TYPE_AUDIO) return "audio/mp4a-latm";
      return "application/octet-stream";
  }
}

static enum AVCodecID mime_to_codec_id(const char *mime) {
  if (!mime) return AV_CODEC_ID_NONE;
  if (strcmp(mime, "video/avc") == 0)            return AV_CODEC_ID_H264;
  if (strcmp(mime, "video/hevc") == 0)           return AV_CODEC_ID_HEVC;
  if (strcmp(mime, "video/x-vnd.on2.vp8") == 0)  return AV_CODEC_ID_VP8;
  if (strcmp(mime, "video/x-vnd.on2.vp9") == 0)  return AV_CODEC_ID_VP9;
  if (strcmp(mime, "video/av01") == 0)           return AV_CODEC_ID_AV1;
  if (strcmp(mime, "video/mp4v-es") == 0)        return AV_CODEC_ID_MPEG4;
  if (strcmp(mime, "audio/mp4a-latm") == 0)      return AV_CODEC_ID_AAC;
  if (strcmp(mime, "audio/mpeg") == 0)           return AV_CODEC_ID_MP3;
  if (strcmp(mime, "audio/vorbis") == 0)         return AV_CODEC_ID_VORBIS;
  if (strcmp(mime, "audio/opus") == 0)           return AV_CODEC_ID_OPUS;
  if (strcmp(mime, "audio/flac") == 0)           return AV_CODEC_ID_FLAC;
  return AV_CODEC_ID_NONE;
}

static int ensure_slot_cap(CodecSlot *s, size_t need) {
  if (need == 0) need = 64;
  if (s->data && s->cap >= need) return 1;
  uint8_t *p = (uint8_t *)realloc(s->data, need);
  if (!p) return 0;
  s->data = p;
  s->cap  = need;
  return 1;
}

/* ============================================================================
 * AMediaFormat
 * ========================================================================== */

int nx_AMediaFormat_delete(NxMediaFormat *fmt) {
  if (!fmt) return AMEDIA_OK;
  if (fmt->codecpar) avcodec_parameters_free(&fmt->codecpar);
  free(fmt);
  return AMEDIA_OK;
}

bool nx_AMediaFormat_getInt32(NxMediaFormat *fmt, const char *name, int32_t *out) {
  if (!fmt || !name || !out) return false;
  if (strcmp(name, "width") == 0) {
    if (!(fmt->has_mask & FMT_HAS_WIDTH)) return false;
    *out = fmt->width; return true;
  }
  if (strcmp(name, "height") == 0) {
    if (!(fmt->has_mask & FMT_HAS_HEIGHT)) return false;
    *out = fmt->height; return true;
  }
  if (strcmp(name, "stride") == 0) {
    if (!(fmt->has_mask & FMT_HAS_STRIDE)) return false;
    *out = fmt->stride; return true;
  }
  if (strcmp(name, "slice-height") == 0) {
    if (!(fmt->has_mask & FMT_HAS_SLICE_HEIGHT)) return false;
    *out = fmt->slice_height; return true;
  }
  if (strcmp(name, "color-format") == 0) {
    if (!(fmt->has_mask & FMT_HAS_COLOR_FORMAT)) return false;
    *out = fmt->color_format; return true;
  }
  if (strcmp(name, "color-standard") == 0) {
    if (!(fmt->has_mask & FMT_HAS_COLOR_STD)) return false;
    *out = fmt->color_standard; return true;
  }
  if (strcmp(name, "color-range") == 0) {
    if (!(fmt->has_mask & FMT_HAS_COLOR_RANGE)) return false;
    *out = fmt->color_range; return true;
  }
  if (strcmp(name, "rotation-degrees") == 0) {
    if (!(fmt->has_mask & FMT_HAS_ROTATION)) return false;
    *out = fmt->rotation; return true;
  }
  if (strcmp(name, "channel-count") == 0) {
    if (!(fmt->has_mask & FMT_HAS_CHANNELS)) return false;
    *out = fmt->channel_count; return true;
  }
  if (strcmp(name, "sample-rate") == 0) {
    if (!(fmt->has_mask & FMT_HAS_SAMPLE_RATE)) return false;
    *out = fmt->sample_rate; return true;
  }
  if (strcmp(name, "encoder-delay") == 0) {
    if (!(fmt->has_mask & FMT_HAS_ENCODER_DELAY)) return false;
    *out = fmt->encoder_delay; return true;
  }
  if (strcmp(name, "frame-rate") == 0) {
    if (!(fmt->has_mask & FMT_HAS_FRAME_RATE)) return false;
    *out = (int32_t)(fmt->frame_rate + 0.5f); return true;
  }
  return false;
}

bool nx_AMediaFormat_getInt64(NxMediaFormat *fmt, const char *name, int64_t *out) {
  if (!fmt || !name || !out) return false;
  if (strcmp(name, "durationUs") == 0) {
    if (!(fmt->has_mask & FMT_HAS_DURATION)) return false;
    *out = fmt->duration_us; return true;
  }
  return false;
}

bool nx_AMediaFormat_getFloat(NxMediaFormat *fmt, const char *name, float *out) {
  if (!fmt || !name || !out) return false;
  if (strcmp(name, "frame-rate") == 0) {
    if (!(fmt->has_mask & FMT_HAS_FRAME_RATE)) return false;
    *out = fmt->frame_rate; return true;
  }
  return false;
}

bool nx_AMediaFormat_getString(NxMediaFormat *fmt, const char *name, const char **out) {
  if (!fmt || !name || !out) return false;
  if (strcmp(name, "mime") == 0) {
    if (!(fmt->has_mask & FMT_HAS_MIME)) return false;
    *out = fmt->mime; return true;
  }
  if (strcmp(name, "language") == 0) {
    if (!(fmt->has_mask & FMT_HAS_LANGUAGE)) return false;
    *out = fmt->language; return true;
  }
  return false;
}

void nx_AMediaFormat_setInt32(NxMediaFormat *fmt, const char *name, int32_t value) {
  if (!fmt || !name) return;
  if (strcmp(name, "width") == 0)            { fmt->width = value; fmt->has_mask |= FMT_HAS_WIDTH; }
  else if (strcmp(name, "height") == 0)      { fmt->height = value; fmt->has_mask |= FMT_HAS_HEIGHT; }
  else if (strcmp(name, "stride") == 0)      { fmt->stride = value; fmt->has_mask |= FMT_HAS_STRIDE; }
  else if (strcmp(name, "slice-height") == 0){ fmt->slice_height = value; fmt->has_mask |= FMT_HAS_SLICE_HEIGHT; }
  else if (strcmp(name, "color-format") == 0){ fmt->color_format = value; fmt->has_mask |= FMT_HAS_COLOR_FORMAT; }
  else if (strcmp(name, "color-standard")==0){ fmt->color_standard = value; fmt->has_mask |= FMT_HAS_COLOR_STD; }
  else if (strcmp(name, "color-range") == 0) { fmt->color_range = value; fmt->has_mask |= FMT_HAS_COLOR_RANGE; }
  else if (strcmp(name, "rotation-degrees")==0){ fmt->rotation = value; fmt->has_mask |= FMT_HAS_ROTATION; }
  else if (strcmp(name, "channel-count")==0) { fmt->channel_count = value; fmt->has_mask |= FMT_HAS_CHANNELS; }
  else if (strcmp(name, "sample-rate") == 0) { fmt->sample_rate = value; fmt->has_mask |= FMT_HAS_SAMPLE_RATE; }
  else if (strcmp(name, "encoder-delay")==0) { fmt->encoder_delay = value; fmt->has_mask |= FMT_HAS_ENCODER_DELAY; }
  else if (strcmp(name, "frame-rate") == 0)  { fmt->frame_rate = (float)value; fmt->has_mask |= FMT_HAS_FRAME_RATE; }
}

/* ============================================================================
 * AMediaDataSource
 * ========================================================================== */

NxMediaDataSource *nx_AMediaDataSource_new(void) {
  return (NxMediaDataSource *)calloc(1, sizeof(NxMediaDataSource));
}

void nx_AMediaDataSource_delete(NxMediaDataSource *src) {
  if (!src) return;
  if (src->close) src->close(src->userdata);
  free(src);
}

void nx_AMediaDataSource_setUserdata(NxMediaDataSource *src, void *userdata) {
  if (src) src->userdata = userdata;
}

void nx_AMediaDataSource_setReadAt(NxMediaDataSource *src,
                                   ssize_t (*cb)(void *, off_t, void *, size_t)) {
  if (src) src->readAt = cb;
}

void nx_AMediaDataSource_setGetSize(NxMediaDataSource *src,
                                    ssize_t (*cb)(void *)) {
  if (src) src->getSize = cb;
}

void nx_AMediaDataSource_setClose(NxMediaDataSource *src,
                                  void (*cb)(void *)) {
  if (src) src->close = cb;
}

/* ============================================================================
 * AMediaExtractor (AVFormatContext + optional custom AVIOContext)
 * ========================================================================== */

static int fd_avio_read(void *opaque, uint8_t *buf, int buf_size) {
  NxMediaExtractor *ex = (NxMediaExtractor *)opaque;
  if (!ex || ex->src_fd < 0 || buf_size <= 0) return AVERROR_EOF;
  int to_read = buf_size;
  if (ex->fd_len > 0) {
    int64_t rem = ex->fd_len - ex->fd_pos;
    if (rem <= 0) return AVERROR_EOF;
    if (to_read > rem) to_read = (int)rem;
  }
  mutexLock(&ex->fd_lock);
  off_t s = lseek(ex->src_fd, (off_t)(ex->fd_base + ex->fd_pos), SEEK_SET);
  ssize_t n = (s >= 0) ? read(ex->src_fd, buf, (size_t)to_read) : -1;
  mutexUnlock(&ex->fd_lock);
  if (n <= 0) return AVERROR_EOF;
  ex->fd_pos += n;
  return (int)n;
}

static int64_t fd_avio_seek(void *opaque, int64_t offset, int whence) {
  NxMediaExtractor *ex = (NxMediaExtractor *)opaque;
  if (!ex || ex->src_fd < 0) return -1;
  int64_t total = ex->fd_len;
  if (total <= 0) {
    mutexLock(&ex->fd_lock);
    off_t end = lseek(ex->src_fd, 0, SEEK_END);
    mutexUnlock(&ex->fd_lock);
    total = (end > ex->fd_base) ? ((int64_t)end - ex->fd_base) : 0;
  }
  if (whence == AVSEEK_SIZE) return total;
  int64_t np = ex->fd_pos;
  if (whence == SEEK_SET)      np = offset;
  else if (whence == SEEK_CUR) np = ex->fd_pos + offset;
  else if (whence == SEEK_END) np = total + offset;
  else return -1;
  if (np < 0) np = 0;
  if (total > 0 && np > total) np = total;
  ex->fd_pos = np;
  return np;
}

static int custom_avio_read(void *opaque, uint8_t *buf, int buf_size) {
  NxMediaExtractor *ex = (NxMediaExtractor *)opaque;
  if (!ex || !ex->custom_src || !ex->custom_src->readAt || buf_size <= 0) return AVERROR_EOF;
  ssize_t n = ex->custom_src->readAt(ex->custom_src->userdata, (off_t)ex->custom_pos, buf, (size_t)buf_size);
  if (n <= 0) return AVERROR_EOF;
  ex->custom_pos += n;
  return (int)n;
}

static int64_t custom_avio_seek(void *opaque, int64_t offset, int whence) {
  NxMediaExtractor *ex = (NxMediaExtractor *)opaque;
  if (!ex || !ex->custom_src) return -1;
  int64_t total = ex->custom_src->getSize ? (int64_t)ex->custom_src->getSize(ex->custom_src->userdata) : -1;
  if (whence == AVSEEK_SIZE) return total;
  int64_t np = ex->custom_pos;
  if (whence == SEEK_SET)      np = offset;
  else if (whence == SEEK_CUR) np = ex->custom_pos + offset;
  else if (whence == SEEK_END && total >= 0) np = total + offset;
  else return -1;
  if (np < 0) np = 0;
  ex->custom_pos = np;
  return np;
}

static void extractor_close_input(NxMediaExtractor *ex) {
  if (!ex) return;
  if (ex->has_pkt && ex->cur_pkt) {
    av_packet_unref(ex->cur_pkt);
    ex->has_pkt = 0;
  }
  if (ex->fmt_ctx) {
    if (ex->avio_ctx && ex->fmt_ctx->pb == ex->avio_ctx) {
      ex->fmt_ctx->pb = NULL;
    }
    avformat_close_input(&ex->fmt_ctx);
  }
  if (ex->avio_ctx) {
    av_freep(&ex->avio_ctx->buffer);
    avio_context_free(&ex->avio_ctx);
  }
  if (ex->owns_fd && ex->src_fd >= 0) close(ex->src_fd);
  ex->src_fd = -1;
  ex->owns_fd = 0;
  ex->custom_src = NULL;
  ex->selected_mask = 0;
}

static bool extractor_fetch_next(NxMediaExtractor *ex) {
  if (!ex || !ex->fmt_ctx || !ex->cur_pkt) return false;
  if (ex->has_pkt) {
    av_packet_unref(ex->cur_pkt);
    ex->has_pkt = 0;
  }
  while (av_read_frame(ex->fmt_ctx, ex->cur_pkt) >= 0) {
    int idx = ex->cur_pkt->stream_index;
    if (idx >= 0 && idx < 64 && (ex->selected_mask & (1ULL << idx))) {
      ex->has_pkt = 1;
      return true;
    }
    av_packet_unref(ex->cur_pkt);
  }
  return false;
}

NxMediaExtractor *nx_AMediaExtractor_new(void) {
  NxMediaExtractor *ex = (NxMediaExtractor *)calloc(1, sizeof(NxMediaExtractor));
  if (!ex) return NULL;
  ex->src_fd  = -1;
  ex->cur_pkt = av_packet_alloc();
  if (!ex->cur_pkt) { free(ex); return NULL; }
  return ex;
}

int nx_AMediaExtractor_delete(NxMediaExtractor *ex) {
  if (!ex) return AMEDIA_OK;
  extractor_close_input(ex);
  if (ex->cur_pkt) av_packet_free(&ex->cur_pkt);
  free(ex);
  return AMEDIA_OK;
}

int nx_AMediaExtractor_setDataSource(NxMediaExtractor *ex, const char *location) {
  if (!ex || !location) return AMEDIA_ERROR_INVALID_PARAMETER;
  extractor_close_input(ex);
  char path[1024];
  decode_file_uri(location, path, sizeof(path));
  int rc = avformat_open_input(&ex->fmt_ctx, path, NULL, NULL);
  if (rc < 0) {
    debugPrintf("[video] extractor setDataSource('%s') FAILED rc=%d\n", path, rc);
    return AMEDIA_ERROR_MALFORMED;
  }
  rc = avformat_find_stream_info(ex->fmt_ctx, NULL);
  if (rc < 0) {
    debugPrintf("[video] extractor find_stream_info('%s') FAILED rc=%d\n", path, rc);
    extractor_close_input(ex);
    return AMEDIA_ERROR_MALFORMED;
  }
  debugPrintf("[video] extractor open('%s') -> %u tracks\n", path, ex->fmt_ctx->nb_streams);
  return AMEDIA_OK;
}

int nx_AMediaExtractor_setDataSourceFd(NxMediaExtractor *ex, int fd, off_t offset, off_t length) {
  if (!ex || fd < 0) return AMEDIA_ERROR_INVALID_PARAMETER;
  extractor_close_input(ex);
  /* Android NDK contract: caller may close(fd) immediately after setDataSourceFd
   * returns. Re-open our own independent fd via libc_shim's fdpath_get(fd) so
   * Unity closing its fd never cuts off FFmpeg after the 32KB AVIO buffer drains. */
  const char *fp = fdpath_get(fd);
  int use_fd = fd;
  int owns = 0;
  if (fp && fp[0] && strcmp(fp, "?") != 0) {
    int own = open(fp, O_RDONLY);
    if (own >= 0) {
      use_fd = own;
      owns = 1;
    }
  }
  ex->src_fd  = use_fd;
  ex->owns_fd = owns;
  ex->fd_base = (offset > 0) ? (int64_t)offset : 0;
  ex->fd_len  = (length > 0 && (int64_t)length < 0x7000000000000000LL) ? (int64_t)length : 0;
  ex->fd_pos  = 0;

  uint8_t *iobuf = (uint8_t *)av_malloc(65536);
  if (!iobuf) { extractor_close_input(ex); return AMEDIA_ERROR_UNKNOWN; }
  ex->avio_ctx = avio_alloc_context(iobuf, 65536, 0, ex, fd_avio_read, NULL, fd_avio_seek);
  if (!ex->avio_ctx) { av_free(iobuf); extractor_close_input(ex); return AMEDIA_ERROR_UNKNOWN; }

  ex->fmt_ctx = avformat_alloc_context();
  if (!ex->fmt_ctx) { extractor_close_input(ex); return AMEDIA_ERROR_UNKNOWN; }
  ex->fmt_ctx->pb = ex->avio_ctx;
  ex->fmt_ctx->flags |= AVFMT_FLAG_CUSTOM_IO;

  int rc = avformat_open_input(&ex->fmt_ctx, NULL, NULL, NULL);
  if (rc < 0) {
    debugPrintf("[video] extractor setDataSourceFd(fd=%d own=%d '%s' off=%lld len=%lld) FAILED rc=%d\n",
                fd, use_fd, fp ? fp : "?", (long long)offset, (long long)length, rc);
    extractor_close_input(ex);
    return AMEDIA_ERROR_MALFORMED;
  }
  rc = avformat_find_stream_info(ex->fmt_ctx, NULL);
  if (rc < 0) {
    extractor_close_input(ex);
    return AMEDIA_ERROR_MALFORMED;
  }
  debugPrintf("[video] extractor openFd(fd=%d -> own=%d '%s' off=%lld len=%lld) -> %u tracks\n",
              fd, use_fd, fp ? fp : "?", (long long)ex->fd_base, (long long)ex->fd_len,
              ex->fmt_ctx->nb_streams);
  return AMEDIA_OK;
}

int nx_AMediaExtractor_setDataSourceCustom(NxMediaExtractor *ex, NxMediaDataSource *src) {
  if (!ex || !src) return AMEDIA_ERROR_INVALID_PARAMETER;
  extractor_close_input(ex);
  ex->custom_src = src;
  ex->custom_pos = 0;

  uint8_t *iobuf = (uint8_t *)av_malloc(32768);
  if (!iobuf) return AMEDIA_ERROR_UNKNOWN;
  ex->avio_ctx = avio_alloc_context(iobuf, 32768, 0, ex, custom_avio_read, NULL, custom_avio_seek);
  if (!ex->avio_ctx) { av_free(iobuf); return AMEDIA_ERROR_UNKNOWN; }

  ex->fmt_ctx = avformat_alloc_context();
  if (!ex->fmt_ctx) { extractor_close_input(ex); return AMEDIA_ERROR_UNKNOWN; }
  ex->fmt_ctx->pb = ex->avio_ctx;
  ex->fmt_ctx->flags |= AVFMT_FLAG_CUSTOM_IO;

  int rc = avformat_open_input(&ex->fmt_ctx, NULL, NULL, NULL);
  if (rc < 0) {
    debugPrintf("[video] extractor setDataSourceCustom FAILED rc=%d\n", rc);
    extractor_close_input(ex);
    return AMEDIA_ERROR_MALFORMED;
  }
  rc = avformat_find_stream_info(ex->fmt_ctx, NULL);
  if (rc < 0) {
    extractor_close_input(ex);
    return AMEDIA_ERROR_MALFORMED;
  }
  debugPrintf("[video] extractor openCustom -> %u tracks\n", ex->fmt_ctx->nb_streams);
  return AMEDIA_OK;
}

size_t nx_AMediaExtractor_getTrackCount(NxMediaExtractor *ex) {
  if (!ex || !ex->fmt_ctx) return 0;
  return (size_t)ex->fmt_ctx->nb_streams;
}

NxMediaFormat *nx_AMediaExtractor_getTrackFormat(NxMediaExtractor *ex, size_t idx) {
  if (!ex || !ex->fmt_ctx || idx >= ex->fmt_ctx->nb_streams) return NULL;
  AVStream *st = ex->fmt_ctx->streams[idx];
  AVCodecParameters *par = st->codecpar;

  NxMediaFormat *fmt = (NxMediaFormat *)calloc(1, sizeof(NxMediaFormat));
  if (!fmt) return NULL;

  fmt->codecpar = avcodec_parameters_alloc();
  if (fmt->codecpar) avcodec_parameters_copy(fmt->codecpar, par);

  const char *mime = codec_id_to_mime(par->codec_id, par->codec_type);
  snprintf(fmt->mime, sizeof(fmt->mime), "%s", mime);
  fmt->has_mask |= FMT_HAS_MIME;

  const AVDictionaryEntry *lang = av_dict_get(st->metadata, "language", NULL, 0);
  snprintf(fmt->language, sizeof(fmt->language), "%s", (lang && lang->value) ? lang->value : "und");
  fmt->has_mask |= FMT_HAS_LANGUAGE;

  int64_t dur_us = 0;
  if (st->duration != AV_NOPTS_VALUE && st->duration > 0) {
    dur_us = av_rescale_q(st->duration, st->time_base, (AVRational){1, 1000000});
  } else if (ex->fmt_ctx->duration != AV_NOPTS_VALUE && ex->fmt_ctx->duration > 0) {
    dur_us = ex->fmt_ctx->duration;
  }
  if (dur_us > 0) {
    fmt->duration_us = dur_us;
    fmt->has_mask |= FMT_HAS_DURATION;
  }

  if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
    int w = par->width & ~1;  if (w < 2) w = par->width;
    int h = par->height & ~1; if (h < 2) h = par->height;
    fmt->width          = w;
    fmt->height         = h;
    fmt->stride         = w;
    fmt->slice_height   = h;
    fmt->color_format   = COLOR_FORMAT_YUV420_PLANAR;
    fmt->color_standard = COLOR_STANDARD_BT709;
    fmt->color_range    = COLOR_RANGE_LIMITED;
    fmt->rotation       = 0;
    fmt->has_mask |= FMT_HAS_WIDTH | FMT_HAS_HEIGHT | FMT_HAS_STRIDE | FMT_HAS_SLICE_HEIGHT |
                     FMT_HAS_COLOR_FORMAT | FMT_HAS_COLOR_STD | FMT_HAS_COLOR_RANGE | FMT_HAS_ROTATION;

    AVRational fr = av_guess_frame_rate(ex->fmt_ctx, st, NULL);
    if (fr.num <= 0 || fr.den <= 0) fr = st->avg_frame_rate;
    if (fr.num <= 0 || fr.den <= 0) fr = st->r_frame_rate;
    float fps = (fr.num > 0 && fr.den > 0) ? ((float)fr.num / (float)fr.den) : 30.0f;
    if (fps < 1.0f || fps > 240.0f) fps = 30.0f;
    fmt->frame_rate = fps;
    fmt->has_mask |= FMT_HAS_FRAME_RATE;
  } else if (par->codec_type == AVMEDIA_TYPE_AUDIO) {
    fmt->channel_count = par->ch_layout.nb_channels > 0 ? par->ch_layout.nb_channels : 2;
    fmt->sample_rate   = par->sample_rate > 0 ? par->sample_rate : 44100;
    fmt->encoder_delay = par->initial_padding > 0 ? par->initial_padding : 0;
    fmt->has_mask |= FMT_HAS_CHANNELS | FMT_HAS_SAMPLE_RATE | FMT_HAS_ENCODER_DELAY;
  }
  return fmt;
}

int nx_AMediaExtractor_selectTrack(NxMediaExtractor *ex, size_t idx) {
  if (!ex || !ex->fmt_ctx || idx >= ex->fmt_ctx->nb_streams || idx >= 64)
    return AMEDIA_ERROR_INVALID_PARAMETER;
  ex->selected_mask |= (1ULL << idx);
  if (!ex->has_pkt) extractor_fetch_next(ex);
  return AMEDIA_OK;
}

ssize_t nx_AMediaExtractor_readSampleData(NxMediaExtractor *ex, uint8_t *buf, size_t capacity) {
  if (!ex || !ex->has_pkt || !ex->cur_pkt) return -1;
  int sz = ex->cur_pkt->size;
  if (sz < 0) return -1;
  size_t copy = (size_t)sz;
  if (copy > capacity) copy = capacity;
  if (buf && copy > 0) memcpy(buf, ex->cur_pkt->data, copy);
  return (ssize_t)copy;
}

int nx_AMediaExtractor_getSampleTrackIndex(NxMediaExtractor *ex) {
  if (!ex || !ex->has_pkt || !ex->cur_pkt) return -1;
  return ex->cur_pkt->stream_index;
}

int64_t nx_AMediaExtractor_getSampleTime(NxMediaExtractor *ex) {
  if (!ex || !ex->fmt_ctx || !ex->has_pkt || !ex->cur_pkt) return -1;
  int idx = ex->cur_pkt->stream_index;
  if (idx < 0 || (unsigned)idx >= ex->fmt_ctx->nb_streams) return -1;
  AVStream *st = ex->fmt_ctx->streams[idx];
  int64_t ts = (ex->cur_pkt->pts != AV_NOPTS_VALUE) ? ex->cur_pkt->pts : ex->cur_pkt->dts;
  if (ts == AV_NOPTS_VALUE) return 0;
  int64_t us = av_rescale_q(ts, st->time_base, (AVRational){1, 1000000});
  return (us < 0) ? 0 : us;
}

bool nx_AMediaExtractor_advance(NxMediaExtractor *ex) {
  if (!ex) return false;
  return extractor_fetch_next(ex);
}

int nx_AMediaExtractor_seekTo(NxMediaExtractor *ex, int64_t seekPosUs, int mode) {
  (void)mode;
  if (!ex || !ex->fmt_ctx) return AMEDIA_ERROR_INVALID_PARAMETER;
  if (seekPosUs < 0) seekPosUs = 0;
  av_seek_frame(ex->fmt_ctx, -1, seekPosUs, AVSEEK_FLAG_BACKWARD);
  extractor_fetch_next(ex);
  return AMEDIA_OK;
}

/* ============================================================================
 * AMediaCodec (AVCodecContext + I420 video / S16 audio output)
 * ========================================================================== */

NxMediaCodec *nx_AMediaCodec_createDecoderByType(const char *mime_type) {
  if (!mime_type) return NULL;
  NxMediaCodec *c = (NxMediaCodec *)calloc(1, sizeof(NxMediaCodec));
  if (!c) return NULL;
  snprintf(c->mime, sizeof(c->mime), "%s", mime_type);
  c->is_video      = (strncmp(mime_type, "video/", 6) == 0);
  c->frame         = av_frame_alloc();
  c->stashed_frame = av_frame_alloc();
  c->pending_pkt   = av_packet_alloc();
  if (!c->frame || !c->stashed_frame || !c->pending_pkt) {
    nx_AMediaCodec_delete(c);
    return NULL;
  }
  return c;
}

int nx_AMediaCodec_delete(NxMediaCodec *c) {
  if (!c) return AMEDIA_OK;
  if (c->dec)           avcodec_free_context(&c->dec);
  if (c->frame)         av_frame_free(&c->frame);
  if (c->stashed_frame) av_frame_free(&c->stashed_frame);
  if (c->pending_pkt)   av_packet_free(&c->pending_pkt);
  if (c->sws)           sws_freeContext(c->sws);
  if (c->swr)           swr_free(&c->swr);
  for (int i = 0; i < NX_IN_BUFS;  i++) free(c->in_bufs[i].data);
  for (int i = 0; i < NX_OUT_BUFS; i++) free(c->out_bufs[i].data);
  free(c);
  return AMEDIA_OK;
}

int nx_AMediaCodec_configure(NxMediaCodec *c, const NxMediaFormat *fmt,
                             void *surface, void *crypto, uint32_t flags) {
  (void)surface; (void)crypto; (void)flags;
  if (!c) return AMEDIA_ERROR_INVALID_PARAMETER;
  if (c->dec) avcodec_free_context(&c->dec);

  enum AVCodecID cid = AV_CODEC_ID_NONE;
  if (fmt && fmt->codecpar && fmt->codecpar->codec_id != AV_CODEC_ID_NONE) {
    cid = fmt->codecpar->codec_id;
  } else {
    cid = mime_to_codec_id((fmt && (fmt->has_mask & FMT_HAS_MIME)) ? fmt->mime : c->mime);
  }
  const AVCodec *avc = avcodec_find_decoder(cid);
  if (!avc) {
    debugPrintf("[video] codec configure('%s' cid=%d) -> decoder not found\n", c->mime, (int)cid);
    return AMEDIA_ERROR_UNSUPPORTED;
  }
  c->dec = avcodec_alloc_context3(avc);
  if (!c->dec) return AMEDIA_ERROR_UNKNOWN;

  if (fmt && fmt->codecpar) {
    int prc = avcodec_parameters_to_context(c->dec, fmt->codecpar);
    if (prc < 0) {
      debugPrintf("[video] avcodec_parameters_to_context rc=%d\n", prc);
      avcodec_free_context(&c->dec);
      return AMEDIA_ERROR_MALFORMED;
    }
  } else if (fmt) {
    if (fmt->has_mask & FMT_HAS_WIDTH)       c->dec->width = fmt->width;
    if (fmt->has_mask & FMT_HAS_HEIGHT)      c->dec->height = fmt->height;
    if (fmt->has_mask & FMT_HAS_SAMPLE_RATE) c->dec->sample_rate = fmt->sample_rate;
  }

  c->is_video = (avc->type == AVMEDIA_TYPE_VIDEO);
  if (c->is_video) {
    c->dec->thread_count = 2;
    c->dec->thread_type  = FF_THREAD_FRAME | FF_THREAD_SLICE;
  }

  int rc = avcodec_open2(c->dec, avc, NULL);
  if (rc < 0) {
    debugPrintf("[video] avcodec_open2(%s) FAILED rc=%d\n", avc->name, rc);
    avcodec_free_context(&c->dec);
    return AMEDIA_ERROR_UNKNOWN;
  }

  if (c->is_video) {
    c->out_w = c->dec->width & ~1;
    c->out_h = c->dec->height & ~1;
    if (c->out_w < 2) c->out_w = (fmt && fmt->width > 0) ? (fmt->width & ~1) : 2;
    if (c->out_h < 2) c->out_h = (fmt && fmt->height > 0) ? (fmt->height & ~1) : 2;
    debugPrintf("[video] codec configure('%s' -> %s %dx%d threads=%d) ok\n",
                c->mime, avc->name, c->out_w, c->out_h, c->dec->thread_count);
  } else {
    c->out_sample_rate = c->dec->sample_rate > 0 ? c->dec->sample_rate : 44100;
    c->out_channels    = c->dec->ch_layout.nb_channels > 0 ? c->dec->ch_layout.nb_channels : 2;
    debugPrintf("[video] audio codec configure('%s' -> %s %dHz %dch) ok\n",
                c->mime, avc->name, c->out_sample_rate, c->out_channels);
  }
  c->format_changed_sent = 0;
  c->eos_queued = 0;
  c->eos_sent   = 0;
  return AMEDIA_OK;
}

int nx_AMediaCodec_setOutputSurface(NxMediaCodec *c, void *surface) {
  (void)c; (void)surface;
  return AMEDIA_OK;
}

int nx_AMediaCodec_start(NxMediaCodec *c) {
  if (!c || !c->dec) return AMEDIA_ERROR_INVALID_PARAMETER;
  return AMEDIA_OK;
}

int nx_AMediaCodec_flush(NxMediaCodec *c) {
  if (!c) return AMEDIA_ERROR_INVALID_PARAMETER;
  if (c->dec) avcodec_flush_buffers(c->dec);
  if (c->has_stashed)     { av_frame_unref(c->stashed_frame); c->has_stashed = 0; }
  if (c->has_pending_pkt) { av_packet_unref(c->pending_pkt);  c->has_pending_pkt = 0; }
  c->eos_queued = 0;
  c->eos_sent   = 0;
  for (int i = 0; i < NX_IN_BUFS;  i++) c->in_bufs[i].in_use = 0;
  for (int i = 0; i < NX_OUT_BUFS; i++) c->out_bufs[i].in_use = 0;
  return AMEDIA_OK;
}

int nx_AMediaCodec_stop(NxMediaCodec *c) {
  return nx_AMediaCodec_flush(c);
}

static void try_flush_pending_pkt(NxMediaCodec *c) {
  if (!c || !c->dec || !c->has_pending_pkt) return;
  int rc = avcodec_send_packet(c->dec, c->pending_pkt);
  if (rc == 0) {
    av_packet_unref(c->pending_pkt);
    c->has_pending_pkt = 0;
    if (c->eos_queued) avcodec_send_packet(c->dec, NULL);
  } else if (rc != AVERROR(EAGAIN)) {
    av_packet_unref(c->pending_pkt);
    c->has_pending_pkt = 0;
  }
}

ssize_t nx_AMediaCodec_dequeueInputBuffer(NxMediaCodec *c, int64_t timeoutUs) {
  (void)timeoutUs;
  if (!c || !c->dec) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
  try_flush_pending_pkt(c);
  if (c->has_pending_pkt) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
  for (int i = 0; i < NX_IN_BUFS; i++) {
    if (!c->in_bufs[i].in_use) {
      c->in_bufs[i].in_use = 1;
      return (ssize_t)i;
    }
  }
  return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
}

uint8_t *nx_AMediaCodec_getInputBuffer(NxMediaCodec *c, size_t idx, size_t *out_size) {
  if (!c || idx >= NX_IN_BUFS) return NULL;
  if (!ensure_slot_cap(&c->in_bufs[idx], NX_IN_CAP)) return NULL;
  if (out_size) *out_size = c->in_bufs[idx].cap;
  return c->in_bufs[idx].data;
}

int nx_AMediaCodec_queueInputBuffer(NxMediaCodec *c, size_t idx, off_t offset,
                                    size_t size, uint64_t time, uint32_t flags) {
  if (!c || !c->dec || idx >= NX_IN_BUFS) return AMEDIA_ERROR_INVALID_PARAMETER;
  CodecSlot *slot = &c->in_bufs[idx];

  if (size > 0 && slot->data && (size_t)offset + size <= slot->cap) {
    AVPacket *pkt = av_packet_alloc();
    if (!pkt) { slot->in_use = 0; return AMEDIA_ERROR_UNKNOWN; }
    if (av_new_packet(pkt, (int)size) == 0) {
      memcpy(pkt->data, slot->data + offset, size);
      pkt->pts = (int64_t)time;
      pkt->dts = AV_NOPTS_VALUE;
      int rc = avcodec_send_packet(c->dec, pkt);
      if (rc == AVERROR(EAGAIN)) {
        av_packet_unref(c->pending_pkt);
        av_packet_move_ref(c->pending_pkt, pkt);
        c->has_pending_pkt = 1;
      }
    }
    av_packet_free(&pkt);
  }
  slot->in_use = 0;

  if (flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
    c->eos_queued = 1;
    if (!c->has_pending_pkt) avcodec_send_packet(c->dec, NULL);
  }
  return AMEDIA_OK;
}

static int pack_video_i420(NxMediaCodec *c, AVFrame *f, int w, int h, uint8_t *dst) {
  const size_t y_size  = (size_t)w * (size_t)h;
  const size_t uv_size = (size_t)(w / 2) * (size_t)(h / 2);
  uint8_t *dst_y = dst;
  uint8_t *dst_u = dst + y_size;
  uint8_t *dst_v = dst + y_size + uv_size;

  if ((f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) &&
      f->width >= w && f->height >= h) {
    for (int y = 0; y < h; y++)
      memcpy(dst_y + (size_t)y * (size_t)w, f->data[0] + (size_t)y * (size_t)f->linesize[0], (size_t)w);
    const int hw = w / 2, hh = h / 2;
    for (int y = 0; y < hh; y++) {
      memcpy(dst_u + (size_t)y * (size_t)hw, f->data[1] + (size_t)y * (size_t)f->linesize[1], (size_t)hw);
      memcpy(dst_v + (size_t)y * (size_t)hw, f->data[2] + (size_t)y * (size_t)f->linesize[2], (size_t)hw);
    }
    return 1;
  }

  if (!c->sws || c->sws_src_w != f->width || c->sws_src_h != f->height ||
      c->sws_src_fmt != f->format || c->sws_dst_w != w || c->sws_dst_h != h) {
    if (c->sws) sws_freeContext(c->sws);
    c->sws = sws_getContext(f->width, f->height, (enum AVPixelFormat)f->format,
                            w, h, AV_PIX_FMT_YUV420P, SWS_BILINEAR, NULL, NULL, NULL);
    c->sws_src_w   = f->width;
    c->sws_src_h   = f->height;
    c->sws_src_fmt = f->format;
    c->sws_dst_w   = w;
    c->sws_dst_h   = h;
  }
  if (!c->sws) return 0;

  uint8_t *dst_planes[4] = { dst_y, dst_u, dst_v, NULL };
  int dst_strides[4]     = { w, w / 2, w / 2, 0 };
  sws_scale(c->sws, (const uint8_t * const *)f->data, f->linesize, 0, f->height,
            dst_planes, dst_strides);
  return 1;
}

ssize_t nx_AMediaCodec_dequeueOutputBuffer(NxMediaCodec *c, NxMediaCodecBufferInfo *info,
                                           int64_t timeoutUs) {
  (void)timeoutUs;
  if (!c || !c->dec || !info) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
  try_flush_pending_pkt(c);

  int slot = -1;
  for (int i = 0; i < NX_OUT_BUFS; i++) {
    if (!c->out_bufs[i].in_use) { slot = i; break; }
  }
  if (slot < 0) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;

  AVFrame *f = NULL;
  if (c->has_stashed) {
    f = c->stashed_frame;
    c->has_stashed = 0;
  } else {
    int rc = avcodec_receive_frame(c->dec, c->frame);
    if (rc == AVERROR_EOF) {
      if (!c->eos_sent) {
        c->eos_sent = 1;
        ensure_slot_cap(&c->out_bufs[slot], 64);
        c->out_bufs[slot].in_use = 1;
        info->offset = 0;
        info->size   = 0;
        info->presentationTimeUs = c->last_pts;
        info->flags  = AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
        return (ssize_t)slot;
      }
      return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    }
    if (rc < 0) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    f = c->frame;
  }

  int64_t pts = (f->best_effort_timestamp != AV_NOPTS_VALUE)
                  ? f->best_effort_timestamp
                  : ((f->pts != AV_NOPTS_VALUE) ? f->pts : c->last_pts);
  if (pts < 0) pts = 0;

  if (c->is_video) {
    int w = f->width & ~1;  if (w < 2) w = 2;
    int h = f->height & ~1; if (h < 2) h = 2;
    if (!c->format_changed_sent || w != c->out_w || h != c->out_h) {
      c->out_w = w;
      c->out_h = h;
      c->format_changed_sent = 1;
      if (f != c->stashed_frame) {
        av_frame_unref(c->stashed_frame);
        av_frame_move_ref(c->stashed_frame, f);
      }
      c->has_stashed = 1;
      return AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED;
    }
    size_t need = (size_t)w * (size_t)h * 3 / 2;
    if (!ensure_slot_cap(&c->out_bufs[slot], need) ||
        !pack_video_i420(c, f, w, h, c->out_bufs[slot].data)) {
      av_frame_unref(f);
      return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    }
    info->offset = 0;
    info->size   = (int32_t)need;
    info->presentationTimeUs = pts;
    info->flags  = 0;
    c->last_pts  = pts;
    c->frames_decoded++;
    if (c->frames_decoded == 1 || c->frames_decoded == 120 || c->frames_decoded == 600) {
      debugPrintf("[video] decoded frame #%d: %dx%d fmt=%d pts=%lldus (%zu bytes I420)\n",
                  c->frames_decoded, w, h, f->format, (long long)pts, need);
    }
    av_frame_unref(f);
    c->out_bufs[slot].in_use = 1;
    return (ssize_t)slot;
  } else {
    int sr = f->sample_rate > 0 ? f->sample_rate : c->out_sample_rate;
    int ch = f->ch_layout.nb_channels > 0 ? f->ch_layout.nb_channels : c->out_channels;
    if (sr <= 0) sr = 44100;
    if (ch <= 0) ch = 2;
    if (!c->format_changed_sent || sr != c->out_sample_rate || ch != c->out_channels) {
      c->out_sample_rate = sr;
      c->out_channels    = ch;
      c->format_changed_sent = 1;
      if (f != c->stashed_frame) {
        av_frame_unref(c->stashed_frame);
        av_frame_move_ref(c->stashed_frame, f);
      }
      c->has_stashed = 1;
      return AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED;
    }
    if (!c->swr || c->swr_rate != sr || c->swr_ch != ch || c->swr_fmt != f->format) {
      if (c->swr) swr_free(&c->swr);
      AVChannelLayout out_layout;
      av_channel_layout_default(&out_layout, ch);
      AVChannelLayout in_layout;
      if (f->ch_layout.nb_channels > 0) av_channel_layout_copy(&in_layout, &f->ch_layout);
      else av_channel_layout_default(&in_layout, ch);
      if (swr_alloc_set_opts2(&c->swr, &out_layout, AV_SAMPLE_FMT_S16, sr,
                              &in_layout, (enum AVSampleFormat)f->format, sr, 0, NULL) == 0) {
        swr_init(c->swr);
      }
      av_channel_layout_uninit(&out_layout);
      av_channel_layout_uninit(&in_layout);
      c->swr_rate = sr;
      c->swr_ch   = ch;
      c->swr_fmt  = f->format;
    }
    if (!c->swr) { av_frame_unref(f); return AMEDIACODEC_INFO_TRY_AGAIN_LATER; }
    size_t need = (size_t)f->nb_samples * (size_t)ch * sizeof(int16_t);
    if (!ensure_slot_cap(&c->out_bufs[slot], need)) {
      av_frame_unref(f);
      return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    }
    uint8_t *out_ptr[1] = { c->out_bufs[slot].data };
    int out_samples = swr_convert(c->swr, out_ptr, f->nb_samples,
                                  (const uint8_t **)f->extended_data, f->nb_samples);
    av_frame_unref(f);
    if (out_samples < 0) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    info->offset = 0;
    info->size   = (int32_t)((size_t)out_samples * (size_t)ch * sizeof(int16_t));
    info->presentationTimeUs = pts;
    info->flags  = 0;
    c->last_pts  = pts;
    c->out_bufs[slot].in_use = 1;
    return (ssize_t)slot;
  }
}

uint8_t *nx_AMediaCodec_getOutputBuffer(NxMediaCodec *c, size_t idx, size_t *out_size) {
  if (!c || idx >= NX_OUT_BUFS) return NULL;
  if (out_size) *out_size = c->out_bufs[idx].cap;
  return c->out_bufs[idx].data;
}

NxMediaFormat *nx_AMediaCodec_getOutputFormat(NxMediaCodec *c) {
  if (!c) return NULL;
  NxMediaFormat *fmt = (NxMediaFormat *)calloc(1, sizeof(NxMediaFormat));
  if (!fmt) return NULL;
  if (c->is_video) {
    snprintf(fmt->mime, sizeof(fmt->mime), "video/raw");
    fmt->width          = c->out_w;
    fmt->height         = c->out_h;
    fmt->stride         = c->out_w;
    fmt->slice_height   = c->out_h;
    fmt->color_format   = COLOR_FORMAT_YUV420_PLANAR;
    fmt->color_standard = COLOR_STANDARD_BT709;
    fmt->color_range    = COLOR_RANGE_LIMITED;
    fmt->has_mask = FMT_HAS_MIME | FMT_HAS_WIDTH | FMT_HAS_HEIGHT | FMT_HAS_STRIDE |
                    FMT_HAS_SLICE_HEIGHT | FMT_HAS_COLOR_FORMAT | FMT_HAS_COLOR_STD | FMT_HAS_COLOR_RANGE;
  } else {
    snprintf(fmt->mime, sizeof(fmt->mime), "audio/raw");
    fmt->channel_count = c->out_channels > 0 ? c->out_channels : 2;
    fmt->sample_rate   = c->out_sample_rate > 0 ? c->out_sample_rate : 44100;
    fmt->has_mask = FMT_HAS_MIME | FMT_HAS_CHANNELS | FMT_HAS_SAMPLE_RATE;
  }
  return fmt;
}

int nx_AMediaCodec_releaseOutputBuffer(NxMediaCodec *c, size_t idx, bool render) {
  (void)render;
  if (!c || idx >= NX_OUT_BUFS) return AMEDIA_ERROR_INVALID_PARAMETER;
  c->out_bufs[idx].in_use = 0;
  return AMEDIA_OK;
}
