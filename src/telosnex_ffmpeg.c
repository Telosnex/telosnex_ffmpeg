#include "telosnex_ffmpeg.h"

#if !defined(__EMSCRIPTEN__) && defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
#define TELOSNEX_FFMPEG_FILE_INPUT 1
#include <fcntl.h>
#include <sys/stat.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#endif
#endif

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if (defined(__unix__) || defined(__APPLE__)) && !defined(__EMSCRIPTEN__)
#include <sys/mman.h>
#include <unistd.h>
#define TELOSNEX_FFMPEG_HAS_DISCARDABLE_MAPPING 1
#else
#define TELOSNEX_FFMPEG_HAS_DISCARDABLE_MAPPING 0
#endif

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
#include <libavcodec/avcodec.h>
#include <libavcodec/version.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

// Scaler flags for converting a decoded frame to RGBA. Without
// SWS_ACCURATE_RND, a same-size conversion takes FFmpeg's unscaled
// YUV-to-RGB fast path, which converts pixel pairs and does not write the
// last column of an odd-width frame with subsampled chroma.
#define TELOSNEX_FFMPEG_YUV_TO_RGBA_FLAGS (SWS_AREA | SWS_ACCURATE_RND)
#endif

// This is a portable ABI boundary, not an exposure of FFmpeg's ABI. All AV*
// types, probing, allocation, and ownership stay inside this translation unit.

TELOSNEX_FFMPEG_EXPORT uint32_t telosnex_ffmpeg_abi_version(void) {
  return TELOSNEX_FFMPEG_ABI_VERSION;
}

TELOSNEX_FFMPEG_EXPORT const char *telosnex_ffmpeg_build_info(void) {
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  return "telosnex_ffmpeg ABI 5; " LIBAVCODEC_IDENT;
#else
  return "telosnex_ffmpeg ABI 5; scaffold (FFmpeg not linked)";
#endif
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_has_ffmpeg(void) {
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  return 1;
#else
  return 0;
#endif
}

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)

static void telosnex_ffmpeg_prepare_ffmpeg(void) {
  // A library must not write decoder diagnostics to its host application's
  // stderr. Status codes remain the public error channel; sanitizer/fuzz
  // harnesses also stay readable when deliberately feeding malformed bytes.
  av_log_set_level(AV_LOG_QUIET);
}

typedef struct telosnex_ffmpeg_memory_input {
  const uint8_t *data;
  size_t length;
  size_t position;
} telosnex_ffmpeg_memory_input;

// libswscale still accepts the legacy full-range YUVJ formats, but logs a
// warning and internally rewrites them to their range-neutral equivalents.
// Normalize before creating the context, then set the source range explicitly.
static enum AVPixelFormat telosnex_ffmpeg_normalize_source_format(
    enum AVPixelFormat format, int *source_full_range) {
  switch (format) {
    case AV_PIX_FMT_YUVJ420P:
      *source_full_range = 1;
      return AV_PIX_FMT_YUV420P;
    case AV_PIX_FMT_YUVJ422P:
      *source_full_range = 1;
      return AV_PIX_FMT_YUV422P;
    case AV_PIX_FMT_YUVJ444P:
      *source_full_range = 1;
      return AV_PIX_FMT_YUV444P;
    case AV_PIX_FMT_YUVJ440P:
      *source_full_range = 1;
      return AV_PIX_FMT_YUV440P;
    case AV_PIX_FMT_YUVJ411P:
      *source_full_range = 1;
      return AV_PIX_FMT_YUV411P;
    default:
      return format;
  }
}

static int telosnex_ffmpeg_set_source_full_range(struct SwsContext *context) {
  int *inverse_table;
  int *table;
  int source_range;
  int destination_range;
  int brightness;
  int contrast;
  int saturation;
  if (sws_getColorspaceDetails(context, &inverse_table, &source_range, &table,
                               &destination_range, &brightness, &contrast,
                               &saturation) < 0) {
    return -1;
  }
  return sws_setColorspaceDetails(context, inverse_table, 1, table,
                                  destination_range, brightness, contrast,
                                  saturation);
}

static int telosnex_ffmpeg_read_memory(void *opaque, uint8_t *buffer,
                                   int buffer_size) {
  telosnex_ffmpeg_memory_input *input = (telosnex_ffmpeg_memory_input *)opaque;
  if (input->position >= input->length) return AVERROR_EOF;

  size_t remaining = input->length - input->position;
  size_t requested = (size_t)buffer_size;
  size_t count = remaining < requested ? remaining : requested;
  memcpy(buffer, input->data + input->position, count);
  input->position += count;
  return (int)count;
}

static int64_t telosnex_ffmpeg_seek_memory(void *opaque, int64_t offset,
                                       int whence) {
  telosnex_ffmpeg_memory_input *input = (telosnex_ffmpeg_memory_input *)opaque;
  if ((whence & AVSEEK_SIZE) != 0) return (int64_t)input->length;

  int64_t base;
  switch (whence & ~AVSEEK_FORCE) {
    case SEEK_SET:
      base = 0;
      break;
    case SEEK_CUR:
      base = (int64_t)input->position;
      break;
    case SEEK_END:
      base = (int64_t)input->length;
      break;
    default:
      return AVERROR(EINVAL);
  }

  if (offset < -base) return AVERROR(EINVAL);
  int64_t position = base + offset;
  if (position < 0 || (uint64_t)position > input->length) {
    return AVERROR(EINVAL);
  }
  input->position = (size_t)position;
  return position;
}

static uint16_t telosnex_ffmpeg_read_le16(const uint8_t *data) {
  return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t telosnex_ffmpeg_read_le32(const uint8_t *data) {
  return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
         ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static uint16_t telosnex_ffmpeg_read_be16(const uint8_t *data) {
  return (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
}

static uint32_t telosnex_ffmpeg_read_be32(const uint8_t *data) {
  return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
         ((uint32_t)data[2] << 8) | data[3];
}

static uint16_t telosnex_ffmpeg_tiff_u16(const uint8_t *data, int little_endian) {
  return little_endian ? telosnex_ffmpeg_read_le16(data)
                       : telosnex_ffmpeg_read_be16(data);
}

static uint32_t telosnex_ffmpeg_tiff_u32(const uint8_t *data, int little_endian) {
  return little_endian ? telosnex_ffmpeg_read_le32(data)
                       : telosnex_ffmpeg_read_be32(data);
}

static uint32_t telosnex_ffmpeg_tiff_orientation(const uint8_t *tiff,
                                             size_t length) {
  if (length < 8) return TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
  int little_endian;
  if (tiff[0] == 'I' && tiff[1] == 'I')
    little_endian = 1;
  else if (tiff[0] == 'M' && tiff[1] == 'M')
    little_endian = 0;
  else
    return TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
  if (telosnex_ffmpeg_tiff_u16(tiff + 2, little_endian) != 42) {
    return TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
  }
  uint32_t ifd_offset = telosnex_ffmpeg_tiff_u32(tiff + 4, little_endian);
  if (ifd_offset > length || length - ifd_offset < 2) {
    return TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
  }
  const uint8_t *ifd = tiff + ifd_offset;
  uint32_t count = telosnex_ffmpeg_tiff_u16(ifd, little_endian);
  if (count > (length - ifd_offset - 2) / 12) {
    return TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
  }
  for (uint32_t index = 0; index < count; index++) {
    const uint8_t *entry = ifd + 2 + (size_t)index * 12;
    if (telosnex_ffmpeg_tiff_u16(entry, little_endian) == 0x0112 &&
        telosnex_ffmpeg_tiff_u16(entry + 2, little_endian) == 3 &&
        telosnex_ffmpeg_tiff_u32(entry + 4, little_endian) == 1) {
      uint32_t orientation = telosnex_ffmpeg_tiff_u16(entry + 8, little_endian);
      return orientation >= 1 && orientation <= 8
                 ? orientation
                 : TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
    }
  }
  return TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
}

// Finds EXIF TIFF payloads in JPEG, PNG, WebP, and standalone TIFF images.
static uint32_t telosnex_ffmpeg_exif_orientation(const uint8_t *input,
                                             size_t length) {
  static const uint8_t png_signature[8] = {0x89, 'P', 'N', 'G',
                                           0x0d, 0x0a, 0x1a, 0x0a};
  if (length >= 8 &&
      ((input[0] == 'I' && input[1] == 'I') ||
       (input[0] == 'M' && input[1] == 'M'))) {
    return telosnex_ffmpeg_tiff_orientation(input, length);
  }
  if (length >= 4 && input[0] == 0xff && input[1] == 0xd8) {
    size_t offset = 2;
    while (offset + 4 <= length) {
      if (input[offset] != 0xff) break;
      uint8_t marker = input[offset + 1];
      offset += 2;
      if (marker == 0xd9 || marker == 0xda) break;
      if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
      uint16_t segment_length = telosnex_ffmpeg_read_be16(input + offset);
      if (segment_length < 2 || segment_length > length - offset) break;
      if (marker == 0xe1 && segment_length >= 8 &&
          memcmp(input + offset + 2, "Exif\0\0", 6) == 0) {
        return telosnex_ffmpeg_tiff_orientation(input + offset + 8,
                                            segment_length - 8);
      }
      offset += segment_length;
    }
  } else if (length >= 8 &&
             memcmp(input, png_signature, sizeof(png_signature)) == 0) {
    size_t offset = 8;
    while (offset + 12 <= length) {
      uint32_t chunk_length = telosnex_ffmpeg_read_be32(input + offset);
      if (chunk_length > length - offset - 12) break;
      if (memcmp(input + offset + 4, "eXIf", 4) == 0) {
        return telosnex_ffmpeg_tiff_orientation(input + offset + 8,
                                            chunk_length);
      }
      offset += (size_t)chunk_length + 12;
    }
  } else if (length >= 12 && memcmp(input, "RIFF", 4) == 0 &&
             memcmp(input + 8, "WEBP", 4) == 0) {
    size_t offset = 12;
    while (offset + 8 <= length) {
      uint32_t chunk_length = telosnex_ffmpeg_read_le32(input + offset + 4);
      if (chunk_length > length - offset - 8) break;
      if (memcmp(input + offset, "EXIF", 4) == 0) {
        const uint8_t *exif = input + offset + 8;
        size_t exif_length = chunk_length;
        if (exif_length >= 6 && memcmp(exif, "Exif\0\0", 6) == 0) {
          exif += 6;
          exif_length -= 6;
        }
        return telosnex_ffmpeg_tiff_orientation(exif, exif_length);
      }
      offset += 8 + (size_t)chunk_length + (chunk_length & 1u);
    }
  }
  return TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
}

typedef struct telosnex_ffmpeg_ico_selection {
  int stream_index;
  uint32_t width;
  uint32_t height;
  uint32_t bits_per_pixel;
  uint32_t data_offset;
  uint32_t data_size;
  int is_png;
} telosnex_ffmpeg_ico_selection;

// Returns 1 for a valid ICO, 0 for another format, and -1 for a malformed ICO
// header. The largest image is preferred, with bit depth breaking area ties.
static int telosnex_ffmpeg_select_ico(const uint8_t *input, size_t input_length,
                                  telosnex_ffmpeg_ico_selection *selection) {
  static const uint8_t png_signature[8] = {0x89, 'P', 'N', 'G',
                                           0x0d, 0x0a, 0x1a, 0x0a};
  if (input_length < 6 || telosnex_ffmpeg_read_le16(input) != 0 ||
      telosnex_ffmpeg_read_le16(input + 2) != 1) {
    return 0;
  }

  uint32_t count = telosnex_ffmpeg_read_le16(input + 4);
  if (count == 0 || count > (input_length - 6) / 16) return -1;

  memset(selection, 0, sizeof(*selection));
  selection->stream_index = -1;
  uint64_t best_area = 0;
  for (uint32_t index = 0; index < count; index++) {
    const uint8_t *entry = input + 6 + (size_t)index * 16;
    uint32_t width = entry[0] == 0 ? 256 : entry[0];
    uint32_t height = entry[1] == 0 ? 256 : entry[1];
    uint32_t bits_per_pixel = telosnex_ffmpeg_read_le16(entry + 6);
    uint32_t data_size = telosnex_ffmpeg_read_le32(entry + 8);
    uint32_t data_offset = telosnex_ffmpeg_read_le32(entry + 12);
    if (data_size < 8 || data_offset > input_length ||
        data_size > input_length - data_offset) {
      continue;
    }

    const uint8_t *image = input + data_offset;
    int is_png = memcmp(image, png_signature, sizeof(png_signature)) == 0;
    if (!is_png &&
        (data_size < 40 || telosnex_ffmpeg_read_le32(image) != 40)) {
      continue;
    }
    if (!is_png && bits_per_pixel == 0 && data_size >= 16) {
      bits_per_pixel = telosnex_ffmpeg_read_le16(image + 14);
    }

    uint64_t area = (uint64_t)width * height;
    if (selection->stream_index < 0 || area > best_area ||
        (area == best_area &&
         bits_per_pixel > selection->bits_per_pixel)) {
      selection->stream_index = (int)index;
      selection->width = width;
      selection->height = height;
      selection->bits_per_pixel = bits_per_pixel;
      selection->data_offset = data_offset;
      selection->data_size = data_size;
      selection->is_png = is_png;
      best_area = area;
    }
  }
  return selection->stream_index < 0 ? -1 : 1;
}

// Extracts the 1-bit AND transparency mask from a classic BMP-backed ICO.
// Returns 1 with an owned, top-down GRAY8 plane, 0 when no separate mask is
// needed, or a negative AVERROR for malformed data/allocation failure.
static int telosnex_ffmpeg_ico_alpha_mask(
    const uint8_t *input, size_t input_length,
    const telosnex_ffmpeg_ico_selection *selection, uint8_t **mask_data,
    uint32_t *mask_width, uint32_t *mask_height) {
  *mask_data = NULL;
  *mask_width = 0;
  *mask_height = 0;
  if (selection->is_png) return 0;
  if (selection->data_size < 40 || selection->data_offset > input_length ||
      selection->data_size > input_length - selection->data_offset) {
    return AVERROR_INVALIDDATA;
  }

  const uint8_t *dib = input + selection->data_offset;
  int32_t dib_width = (int32_t)telosnex_ffmpeg_read_le32(dib + 4);
  int32_t doubled_height = (int32_t)telosnex_ffmpeg_read_le32(dib + 8);
  uint32_t bits_per_pixel = telosnex_ffmpeg_read_le16(dib + 14);
  uint32_t compression = telosnex_ffmpeg_read_le32(dib + 16);
  uint32_t colors_used = telosnex_ffmpeg_read_le32(dib + 32);
  if (bits_per_pixel >= 32) return 0;
  if (dib_width <= 0 || doubled_height == 0 ||
      doubled_height == INT32_MIN || bits_per_pixel == 0 || compression != 0) {
    return AVERROR_INVALIDDATA;
  }

  uint32_t width = (uint32_t)dib_width;
  uint32_t total_height = (uint32_t)(doubled_height < 0 ? -doubled_height
                                                        : doubled_height);
  if ((total_height & 1) != 0) return AVERROR_INVALIDDATA;
  uint32_t height = total_height / 2;
  if (width != selection->width || height != selection->height ||
      (uint64_t)width * height > SIZE_MAX) {
    return AVERROR_INVALIDDATA;
  }

  uint32_t palette_entries = colors_used;
  if (palette_entries == 0 && bits_per_pixel <= 8) {
    palette_entries = 1u << bits_per_pixel;
  }
  uint64_t xor_offset = 40u + (uint64_t)palette_entries * 4u;
  uint64_t xor_stride = (((uint64_t)width * bits_per_pixel + 31u) / 32u) * 4u;
  uint64_t mask_stride = (((uint64_t)width + 31u) / 32u) * 4u;
  uint64_t mask_offset = xor_offset + xor_stride * height;
  uint64_t required_size = mask_offset + mask_stride * height;
  if (required_size > selection->data_size) return AVERROR_INVALIDDATA;

  uint8_t *alpha = (uint8_t *)malloc((size_t)width * height);
  if (alpha == NULL) return AVERROR(ENOMEM);
  const uint8_t *mask = dib + mask_offset;
  int bottom_up = doubled_height > 0;
  for (uint32_t y = 0; y < height; y++) {
    uint32_t mask_y = bottom_up ? height - 1 - y : y;
    const uint8_t *row = mask + (size_t)mask_y * mask_stride;
    for (uint32_t x = 0; x < width; x++) {
      alpha[(size_t)y * width + x] =
          (row[x / 8] & (uint8_t)(0x80u >> (x & 7))) != 0 ? 0 : 255;
    }
  }
  *mask_data = alpha;
  *mask_width = width;
  *mask_height = height;
  return 1;
}

static int telosnex_ffmpeg_has_iso_brand(const char *brands,
                                     const char expected[4]) {
  if (brands == NULL) return 0;
  size_t length = strlen(brands);
  for (size_t offset = 0; offset + 4 <= length; offset += 4) {
    if (memcmp(brands + offset, expected, 4) == 0) return 1;
  }
  return 0;
}

static int telosnex_ffmpeg_is_avif(AVFormatContext *format_context) {
  const AVDictionaryEntry *major_brand =
      av_dict_get(format_context->metadata, "major_brand", NULL, 0);
  const AVDictionaryEntry *compatible_brands =
      av_dict_get(format_context->metadata, "compatible_brands", NULL, 0);
  const char *major = major_brand == NULL ? NULL : major_brand->value;
  const char *compatible =
      compatible_brands == NULL ? NULL : compatible_brands->value;
  return telosnex_ffmpeg_has_iso_brand(major, "avif") ||
         telosnex_ffmpeg_has_iso_brand(major, "avis") ||
         telosnex_ffmpeg_has_iso_brand(compatible, "avif") ||
         telosnex_ffmpeg_has_iso_brand(compatible, "avis");
}

static int telosnex_ffmpeg_is_image_codec(AVFormatContext *format_context,
                                      enum AVCodecID codec_id) {
  switch (codec_id) {
    case AV_CODEC_ID_MJPEG:
    case AV_CODEC_ID_PNG:
    case AV_CODEC_ID_APNG:
    case AV_CODEC_ID_WEBP:
    case AV_CODEC_ID_WEBP_ANIM:
    case AV_CODEC_ID_GIF:
    case AV_CODEC_ID_BMP:
    case AV_CODEC_ID_TIFF:
    case AV_CODEC_ID_PSD:
      return 1;
    case AV_CODEC_ID_AV1:
      // AV1 also appears in ordinary MP4 video. Only accept it when the
      // ISO-BMFF brands explicitly identify AVIF/AVIS image content.
      return telosnex_ffmpeg_is_avif(format_context);
    default:
      return 0;
  }
}

static int telosnex_ffmpeg_is_alpha_stream(const AVStream *stream);

static uint32_t telosnex_ffmpeg_format_for_stream(
    AVFormatContext *format_context, const AVStream *stream, int is_ico) {
  if (is_ico) return TELOSNEX_FFMPEG_IMAGE_FORMAT_ICO;
  switch (stream->codecpar->codec_id) {
    case AV_CODEC_ID_MJPEG:
      return TELOSNEX_FFMPEG_IMAGE_FORMAT_JPEG;
    case AV_CODEC_ID_APNG:
      return TELOSNEX_FFMPEG_IMAGE_FORMAT_APNG;
    case AV_CODEC_ID_PNG:
      return format_context->iformat != NULL &&
                     strcmp(format_context->iformat->name, "apng") == 0
                 ? TELOSNEX_FFMPEG_IMAGE_FORMAT_APNG
                 : TELOSNEX_FFMPEG_IMAGE_FORMAT_PNG;
    case AV_CODEC_ID_WEBP:
    case AV_CODEC_ID_WEBP_ANIM:
      return TELOSNEX_FFMPEG_IMAGE_FORMAT_WEBP;
    case AV_CODEC_ID_GIF:
      return TELOSNEX_FFMPEG_IMAGE_FORMAT_GIF;
    case AV_CODEC_ID_BMP:
      return TELOSNEX_FFMPEG_IMAGE_FORMAT_BMP;
    case AV_CODEC_ID_TIFF:
      return TELOSNEX_FFMPEG_IMAGE_FORMAT_TIFF;
    case AV_CODEC_ID_AV1:
      return telosnex_ffmpeg_is_avif(format_context)
                 ? TELOSNEX_FFMPEG_IMAGE_FORMAT_AVIF
                 : TELOSNEX_FFMPEG_IMAGE_FORMAT_UNKNOWN;
    case AV_CODEC_ID_PSD:
      return TELOSNEX_FFMPEG_IMAGE_FORMAT_PSD;
    default:
      return TELOSNEX_FFMPEG_IMAGE_FORMAT_UNKNOWN;
  }
}

static int32_t telosnex_ffmpeg_alpha_hint(AVFormatContext *format_context,
                                      const AVStream *stream, int is_ico,
                                      const telosnex_ffmpeg_ico_selection *ico) {
  if (is_ico) {
    if (ico->is_png || ico->bits_per_pixel == 32) return 1;
    return ico->bits_per_pixel < 32 ? 1 : -1;  // Classic ICO AND mask.
  }
  if (stream->codecpar->codec_id == AV_CODEC_ID_AV1) {
    for (unsigned index = 0; index < format_context->nb_streams; index++) {
      if (format_context->streams[index] != stream &&
          telosnex_ffmpeg_is_alpha_stream(format_context->streams[index])) {
        return 1;
      }
    }
  }
  const AVPixFmtDescriptor *description = NULL;
  if (stream->codecpar->format >= 0) {
    description =
        av_pix_fmt_desc_get((enum AVPixelFormat)stream->codecpar->format);
    if (description != NULL &&
        (description->flags & AV_PIX_FMT_FLAG_ALPHA) != 0) {
      return 1;
    }
  }
  switch (stream->codecpar->codec_id) {
    case AV_CODEC_ID_MJPEG:
    case AV_CODEC_ID_AV1:
      return 0;
    case AV_CODEC_ID_GIF:
    case AV_CODEC_ID_WEBP:
    case AV_CODEC_ID_WEBP_ANIM:
      // Transparency can be signaled by a palette entry or container feature
      // that is not reflected in codecpar->format.
      return -1;
    case AV_CODEC_ID_PNG:
    case AV_CODEC_ID_APNG:
      if (stream->codecpar->format == AV_PIX_FMT_PAL8) return -1;
      return description == NULL ? -1 : 0;
    case AV_CODEC_ID_BMP:
    case AV_CODEC_ID_TIFF:
    case AV_CODEC_ID_PSD:
      return description == NULL ? -1 : 0;
    default:
      return -1;
  }
}

static int telosnex_ffmpeg_is_alpha_stream(const AVStream *stream) {
  const AVDictionaryEntry *title =
      av_dict_get(stream->metadata, "title", NULL, 0);
  return title != NULL && strcmp(title->value, "Alpha") == 0;
}

static int telosnex_ffmpeg_receive_first_frames(
    AVFormatContext *format_context, AVCodecContext *color_codec_context,
    int color_stream_index, AVFrame *color_frame,
    AVCodecContext *alpha_codec_context, int alpha_stream_index,
    AVFrame *alpha_frame, AVPacket *packet) {
  int color_received = 0;
  int alpha_received = alpha_codec_context == NULL;
  int result;

  while ((result = av_read_frame(format_context, packet)) >= 0) {
    AVCodecContext *codec_context = NULL;
    AVFrame *frame = NULL;
    int *received = NULL;
    if (packet->stream_index == color_stream_index && !color_received) {
      codec_context = color_codec_context;
      frame = color_frame;
      received = &color_received;
    } else if (packet->stream_index == alpha_stream_index && !alpha_received) {
      codec_context = alpha_codec_context;
      frame = alpha_frame;
      received = &alpha_received;
    }

    if (codec_context != NULL) {
      result = avcodec_send_packet(codec_context, packet);
      av_packet_unref(packet);
      if (result < 0 && result != AVERROR(EAGAIN)) return result;

      result = avcodec_receive_frame(codec_context, frame);
      if (result >= 0)
        *received = 1;
      else if (result != AVERROR(EAGAIN))
        return result;
    } else {
      av_packet_unref(packet);
    }

    if (color_received && alpha_received) return 0;
  }

  // Some decoders delay their first frame until end-of-stream.
  if (!color_received) {
    result = avcodec_send_packet(color_codec_context, NULL);
    if (result < 0 && result != AVERROR_EOF) return result;
    result = avcodec_receive_frame(color_codec_context, color_frame);
    if (result < 0) return result;
    color_received = 1;
  }
  if (!alpha_received) {
    result = avcodec_send_packet(alpha_codec_context, NULL);
    if (result < 0 && result != AVERROR_EOF) return result;
    result = avcodec_receive_frame(alpha_codec_context, alpha_frame);
    if (result < 0) return result;
    alpha_received = 1;
  }
  return color_received && alpha_received ? 0 : AVERROR_INVALIDDATA;
}

#endif

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_probe_image(
    const uint8_t *input, uint32_t input_length,
    telosnex_ffmpeg_image_info *output) {
  if (output == NULL) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  memset(output, 0, sizeof(*output));
  if (input == NULL || input_length == 0) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  output->orientation = TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
  output->has_alpha = -1;
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_prepare_ffmpeg();
  const int avio_buffer_size = 4096;
  int32_t status = TELOSNEX_FFMPEG_ERROR_DECODE;
  int stream_index = -1;
  int ico_status;
  telosnex_ffmpeg_ico_selection ico_selection;
  AVIOContext *avio_context = NULL;
  AVFormatContext *format_context = NULL;
  uint8_t *avio_buffer = NULL;
  telosnex_ffmpeg_memory_input memory_input = {input, input_length, 0};

  ico_status = telosnex_ffmpeg_select_ico(input, input_length, &ico_selection);
  if (ico_status < 0) goto cleanup;
  avio_buffer = (uint8_t *)av_malloc((size_t)avio_buffer_size);
  if (avio_buffer == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }
  avio_context = avio_alloc_context(
      avio_buffer, avio_buffer_size, 0, &memory_input, telosnex_ffmpeg_read_memory,
      NULL, telosnex_ffmpeg_seek_memory);
  if (avio_context == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }
  avio_buffer = NULL;
  format_context = avformat_alloc_context();
  if (format_context == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }
  format_context->pb = avio_context;
  format_context->flags |= AVFMT_FLAG_CUSTOM_IO;
  if (avformat_open_input(&format_context, NULL, NULL, NULL) < 0) {
    status = TELOSNEX_FFMPEG_ERROR_NOT_IMAGE;
    goto cleanup;
  }
  // Populate dimensions, pixel-format hints, and advertised frame counts.
  avformat_find_stream_info(format_context, NULL);
  stream_index = ico_status > 0
                     ? ico_selection.stream_index
                     : av_find_best_stream(format_context, AVMEDIA_TYPE_VIDEO,
                                           -1, -1, NULL, 0);
  if (stream_index < 0 ||
      (unsigned)stream_index >= format_context->nb_streams) {
    status = TELOSNEX_FFMPEG_ERROR_NOT_IMAGE;
    goto cleanup;
  }
  AVStream *stream = format_context->streams[stream_index];
  if (!telosnex_ffmpeg_is_image_codec(format_context,
                                  stream->codecpar->codec_id)) {
    status = TELOSNEX_FFMPEG_ERROR_NOT_IMAGE;
    goto cleanup;
  }
  uint32_t format = telosnex_ffmpeg_format_for_stream(
      format_context, stream, ico_status > 0);
  if (format == TELOSNEX_FFMPEG_IMAGE_FORMAT_UNKNOWN) {
    status = TELOSNEX_FFMPEG_ERROR_NOT_IMAGE;
    goto cleanup;
  }
  int width = ico_status > 0 ? (int)ico_selection.width
                             : stream->codecpar->width;
  int height = ico_status > 0 ? (int)ico_selection.height
                              : stream->codecpar->height;
  if (width <= 0 || height <= 0 ||
      (int64_t)width * height > 100000000) {
    status = TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
    goto cleanup;
  }
  uint32_t orientation = telosnex_ffmpeg_exif_orientation(input, input_length);
  output->format = format;
  output->width = (uint32_t)width;
  output->height = (uint32_t)height;
  output->orientation = orientation;
  output->display_width = orientation >= 5 ? (uint32_t)height : (uint32_t)width;
  output->display_height = orientation >= 5 ? (uint32_t)width : (uint32_t)height;
  output->frame_count =
      stream->nb_frames > 0 && (uint64_t)stream->nb_frames <= UINT32_MAX
          ? (uint32_t)stream->nb_frames
          : 0;
  if (output->frame_count == 0 && format != TELOSNEX_FFMPEG_IMAGE_FORMAT_APNG &&
      format != TELOSNEX_FFMPEG_IMAGE_FORMAT_GIF &&
      format != TELOSNEX_FFMPEG_IMAGE_FORMAT_WEBP) {
    output->frame_count = 1;
  }
  output->has_alpha = telosnex_ffmpeg_alpha_hint(
      format_context, stream, ico_status > 0, &ico_selection);
  status = TELOSNEX_FFMPEG_OK;

cleanup:
  avformat_close_input(&format_context);
  if (avio_context != NULL) {
    av_freep(&avio_context->buffer);
    avio_context_free(&avio_context);
  }
  av_free(avio_buffer);
  return status;
#else
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)

typedef struct telosnex_ffmpeg_box_cell {
  uint64_t red;
  uint64_t green;
  uint64_t blue;
  uint64_t alpha;
  uint64_t count;
} telosnex_ffmpeg_box_cell;

static void telosnex_ffmpeg_box_dimensions(uint32_t source_width,
                                        uint32_t source_height,
                                        uint32_t max_dimension,
                                        uint32_t *destination_width,
                                        uint32_t *destination_height) {
  *destination_width = source_width;
  *destination_height = source_height;
  if (source_width <= max_dimension && source_height <= max_dimension)
    return;

  if (source_width >= source_height) {
    *destination_width = max_dimension;
    *destination_height =
        (uint32_t)(((uint64_t)source_height * max_dimension) / source_width);
  } else {
    *destination_height = max_dimension;
    *destination_width =
        (uint32_t)(((uint64_t)source_width * max_dimension) / source_height);
  }
  if (*destination_width == 0)
    *destination_width = 1;
  if (*destination_height == 0)
    *destination_height = 1;
}

static void telosnex_ffmpeg_finish_box_row(const telosnex_ffmpeg_box_cell *cells,
                                        uint32_t destination_width,
                                        uint32_t destination_y,
                                        uint32_t alpha_mode,
                                        uint8_t *destination) {
  uint8_t *output_pixel =
      destination + (size_t)destination_y * destination_width * 4u;
  for (uint32_t x = 0; x < destination_width; x++, output_pixel += 4) {
    const telosnex_ffmpeg_box_cell *cell = cells + x;
    if (cell->count == 0)
      continue;
    const uint64_t half = cell->count >> 1;
    output_pixel[0] = (uint8_t)((cell->red + half) / cell->count);
    output_pixel[1] = (uint8_t)((cell->green + half) / cell->count);
    output_pixel[2] = (uint8_t)((cell->blue + half) / cell->count);
    output_pixel[3] = alpha_mode == TELOSNEX_FFMPEG_BOX_ALPHA_OPAQUE_ONLY
                          ? 255u
                          : (uint8_t)((cell->alpha + half) / cell->count);
  }
}

typedef struct telosnex_ffmpeg_rgba_scratch {
  uint8_t *data;
  size_t length;
  size_t discarded_length;
  int is_mapping;
} telosnex_ffmpeg_rgba_scratch;

static int telosnex_ffmpeg_allocate_rgba_scratch(
    size_t length, telosnex_ffmpeg_rgba_scratch *scratch) {
  memset(scratch, 0, sizeof(*scratch));
#if TELOSNEX_FFMPEG_HAS_DISCARDABLE_MAPPING
  void *mapping = mmap(NULL, length, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping != MAP_FAILED) {
    scratch->data = (uint8_t *)mapping;
    scratch->length = length;
    scratch->is_mapping = 1;
    return 0;
  }
#endif
  scratch->data = (uint8_t *)malloc(length);
  if (scratch->data == NULL) return -1;
  scratch->length = length;
  return 0;
}

static void telosnex_ffmpeg_discard_rgba_scratch(
    telosnex_ffmpeg_rgba_scratch *scratch, size_t completed_length) {
#if TELOSNEX_FFMPEG_HAS_DISCARDABLE_MAPPING
  if (!scratch->is_mapping || completed_length <= scratch->discarded_length)
    return;
  const long system_page_size = sysconf(_SC_PAGESIZE);
  if (system_page_size <= 0) return;
  const size_t page_size = (size_t)system_page_size;
  const size_t discard_end = (completed_length / page_size) * page_size;
  if (discard_end <= scratch->discarded_length) return;
  // The mapping remains valid for libswscale's full-frame destination offsets,
  // but completed physical pages no longer contribute to resident memory.
  (void)madvise(scratch->data + scratch->discarded_length,
                discard_end - scratch->discarded_length, MADV_DONTNEED);
  scratch->discarded_length = discard_end;
#else
  (void)scratch;
  (void)completed_length;
#endif
}

static void telosnex_ffmpeg_release_rgba_scratch(
    telosnex_ffmpeg_rgba_scratch *scratch) {
  if (scratch->data == NULL) return;
#if TELOSNEX_FFMPEG_HAS_DISCARDABLE_MAPPING
  if (scratch->is_mapping) {
    (void)munmap(scratch->data, scratch->length);
    memset(scratch, 0, sizeof(*scratch));
    return;
  }
#endif
  free(scratch->data);
  memset(scratch, 0, sizeof(*scratch));
}

// Uses one full-frame libswscale context so every RGBA byte is identical to a
// normal decode. Source slices make completed output rows available while the
// conversion is in progress; each row is folded immediately. On POSIX native
// targets, sparse virtual storage preserves libswscale's global destination
// offsets while completed physical pages are discarded after accumulation.
static int32_t telosnex_ffmpeg_box_average_frame_rgba(
    const AVFrame *frame, enum AVPixelFormat source_format,
    int source_full_range, const uint8_t *external_alpha,
    uint32_t max_dimension, uint32_t alpha_mode, telosnex_ffmpeg_image *output) {
  const uint32_t source_width = (uint32_t)frame->width;
  const uint32_t source_height = (uint32_t)frame->height;
  uint32_t destination_width;
  uint32_t destination_height;
  telosnex_ffmpeg_box_dimensions(source_width, source_height, max_dimension,
                              &destination_width, &destination_height);

  const uint64_t destination_length =
      (uint64_t)destination_width * destination_height * 4u;
  const uint64_t scratch_length =
      (uint64_t)source_width * source_height * 4u;
  if (source_width > INT_MAX / 4u || destination_length > UINT32_MAX ||
      scratch_length > SIZE_MAX ||
      (uint64_t)destination_width * sizeof(telosnex_ffmpeg_box_cell) > SIZE_MAX) {
    return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
  }

  int32_t status = TELOSNEX_FFMPEG_ERROR_DECODE;
  uint8_t *destination = (uint8_t *)calloc(1, (size_t)destination_length);
  telosnex_ffmpeg_box_cell *cells = (telosnex_ffmpeg_box_cell *)calloc(
      destination_width, sizeof(telosnex_ffmpeg_box_cell));
  telosnex_ffmpeg_rgba_scratch scratch;
  memset(&scratch, 0, sizeof(scratch));
  struct SwsContext *scale_context = NULL;
  if (destination == NULL || cells == NULL ||
      telosnex_ffmpeg_allocate_rgba_scratch((size_t)scratch_length, &scratch) < 0) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }

  const AVPixFmtDescriptor *description = av_pix_fmt_desc_get(source_format);
  if (description == NULL) goto cleanup;
  scale_context = sws_getContext(
      frame->width, frame->height, source_format, frame->width, frame->height,
      AV_PIX_FMT_RGBA, TELOSNEX_FFMPEG_YUV_TO_RGBA_FLAGS, NULL, NULL, NULL);
  if (scale_context == NULL ||
      (source_full_range &&
       telosnex_ffmpeg_set_source_full_range(scale_context) < 0)) {
    goto cleanup;
  }

  uint8_t *destination_data[4] = {scratch.data, NULL, NULL, NULL};
  const int destination_linesize[4] = {(int)source_width * 4, 0, 0, 0};
  uint32_t produced_y = 0;
  uint32_t current_destination_y = 0;
  for (uint32_t slice_start = 0; slice_start < source_height;
       slice_start += 64u) {
    const uint32_t slice_height =
        source_height - slice_start < 64u ? source_height - slice_start : 64u;
    const uint8_t *source_data[4] = {NULL, NULL, NULL, NULL};
    for (int plane = 0; plane < 4; plane++) {
      source_data[plane] = frame->data[plane];
      if (source_data[plane] == NULL ||
          ((description->flags & AV_PIX_FMT_FLAG_PAL) != 0 && plane == 1)) {
        continue;
      }
      const int vertical_shift =
          plane == 1 || plane == 2 ? description->log2_chroma_h : 0;
      source_data[plane] += (ptrdiff_t)frame->linesize[plane] *
                            (ptrdiff_t)(slice_start >> vertical_shift);
    }

    const int produced_rows =
        sws_scale(scale_context, source_data, frame->linesize, (int)slice_start,
                  (int)slice_height, destination_data, destination_linesize);
    if (produced_rows < 0 ||
        (uint32_t)produced_rows > source_height - produced_y) {
      goto cleanup;
    }

    const uint32_t produced_end = produced_y + (uint32_t)produced_rows;
    for (uint32_t source_y = produced_y; source_y < produced_end; source_y++) {
      const uint32_t destination_y =
          (uint32_t)(((uint64_t)source_y * destination_height) / source_height);
      if (destination_y != current_destination_y) {
        telosnex_ffmpeg_finish_box_row(cells, destination_width,
                                    current_destination_y, alpha_mode,
                                    destination);
        memset(cells, 0,
               (size_t)destination_width * sizeof(telosnex_ffmpeg_box_cell));
        current_destination_y = destination_y;
      }

      const uint8_t *row =
          scratch.data + (size_t)source_y * destination_linesize[0];
      for (uint32_t destination_x = 0; destination_x < destination_width;
           destination_x++) {
        const uint32_t source_x_start =
            destination_width == source_width
                ? destination_x
                : (uint32_t)(((uint64_t)destination_x * source_width +
                              destination_width - 1u) /
                             destination_width);
        const uint32_t source_x_end =
            destination_width == source_width
                ? destination_x + 1u
                : (uint32_t)(((uint64_t)(destination_x + 1u) * source_width +
                              destination_width - 1u) /
                             destination_width);
        telosnex_ffmpeg_box_cell *cell = cells + destination_x;
        const uint8_t *pixel = row + (size_t)source_x_start * 4u;
        for (uint32_t source_x = source_x_start; source_x < source_x_end;
             source_x++, pixel += 4) {
          const uint8_t alpha =
              external_alpha == NULL
                  ? pixel[3]
                  : external_alpha[(size_t)source_y * source_width + source_x];
          if (alpha_mode == TELOSNEX_FFMPEG_BOX_ALPHA_OPAQUE_ONLY &&
              alpha != 255u) {
            continue;
          }
          cell->red += pixel[0];
          cell->green += pixel[1];
          cell->blue += pixel[2];
          cell->alpha += alpha;
          cell->count++;
        }
      }
    }
    produced_y = produced_end;
    telosnex_ffmpeg_discard_rgba_scratch(
        &scratch, (size_t)produced_y * destination_linesize[0]);
  }
  if (produced_y != source_height) goto cleanup;

  telosnex_ffmpeg_finish_box_row(cells, destination_width, current_destination_y,
                              alpha_mode, destination);
  output->data = destination;
  output->length = (uint32_t)destination_length;
  output->width = destination_width;
  output->height = destination_height;
  output->stride = destination_width * 4u;
  output->pixel_format = TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888;
  destination = NULL;
  status = TELOSNEX_FFMPEG_OK;

cleanup:
  sws_freeContext(scale_context);
  telosnex_ffmpeg_release_rgba_scratch(&scratch);
  free(cells);
  free(destination);
  return status;
}

#endif

static int32_t telosnex_ffmpeg_decode_image_rgba_impl(
    const uint8_t *input,
    uint32_t input_length,
    uint32_t max_width,
    uint32_t max_height,
    uint32_t box_max_dimension,
    uint32_t box_alpha_mode,
    telosnex_ffmpeg_image *output) {
  if (output == NULL) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  memset(output, 0, sizeof(*output));
  if (input == NULL || input_length == 0) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_prepare_ffmpeg();
  const int avio_buffer_size = 4096;
  const int64_t max_source_pixels = 100000000;
  int32_t status = TELOSNEX_FFMPEG_ERROR_DECODE;
  int stream_index = -1;
  int alpha_stream_index = -1;
  int ico_status;
  telosnex_ffmpeg_ico_selection ico_selection;
  AVIOContext *avio_context = NULL;
  AVFormatContext *format_context = NULL;
  AVCodecContext *codec_context = NULL;
  AVCodecContext *alpha_codec_context = NULL;
  const AVCodec *alpha_codec = NULL;
  AVPacket *packet = NULL;
  AVFrame *frame = NULL;
  AVFrame *alpha_frame = NULL;
  struct SwsContext *scale_context = NULL;
  struct SwsContext *alpha_scale_context = NULL;
  uint8_t *avio_buffer = NULL;
  uint8_t *rgba = NULL;
  uint8_t *alpha = NULL;
  uint8_t *ico_alpha = NULL;
  uint32_t ico_alpha_width = 0;
  uint32_t ico_alpha_height = 0;
  telosnex_ffmpeg_memory_input memory_input = {input, input_length, 0};

  ico_status = telosnex_ffmpeg_select_ico(input, input_length, &ico_selection);
  if (ico_status < 0) {
    status = TELOSNEX_FFMPEG_ERROR_DECODE;
    goto cleanup;
  }

  avio_buffer = (uint8_t *)av_malloc((size_t)avio_buffer_size);
  if (avio_buffer == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }
  avio_context = avio_alloc_context(
      avio_buffer, avio_buffer_size, 0, &memory_input, telosnex_ffmpeg_read_memory,
      NULL, telosnex_ffmpeg_seek_memory);
  if (avio_context == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }
  // Ownership of the buffer has moved into the AVIO context.
  avio_buffer = NULL;

  format_context = avformat_alloc_context();
  if (format_context == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }
  format_context->pb = avio_context;
  format_context->flags |= AVFMT_FLAG_CUSTOM_IO;

  if (avformat_open_input(&format_context, NULL, NULL, NULL) < 0) {
    status = TELOSNEX_FFMPEG_ERROR_NOT_IMAGE;
    goto cleanup;
  }

  if (ico_status > 0) {
    stream_index = ico_selection.stream_index;
    if (stream_index < 0 ||
        (unsigned)stream_index >= format_context->nb_streams) {
      status = TELOSNEX_FFMPEG_ERROR_DECODE;
      goto cleanup;
    }
  } else {
    stream_index = av_find_best_stream(format_context, AVMEDIA_TYPE_VIDEO, -1,
                                       -1, NULL, 0);
  }
  if (stream_index < 0) {
    status = TELOSNEX_FFMPEG_ERROR_NOT_IMAGE;
    goto cleanup;
  }

  AVStream *stream = format_context->streams[stream_index];
  if (stream->codecpar->codec_id == AV_CODEC_ID_AV1 &&
      (stream->disposition & AV_DISPOSITION_DEPENDENT) != 0) {
    // FFmpeg exposes AVIF grid cells as dependent streams but does not compose
    // the primary grid image. Reject rather than return one tile.
    status = TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
    goto cleanup;
  }
  if (!telosnex_ffmpeg_is_image_codec(format_context,
                                  stream->codecpar->codec_id)) {
    status = TELOSNEX_FFMPEG_ERROR_NOT_IMAGE;
    goto cleanup;
  }
  const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
  if (codec == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
    goto cleanup;
  }

  if (stream->codecpar->codec_id == AV_CODEC_ID_AV1) {
    for (unsigned index = 0; index < format_context->nb_streams; index++) {
      AVStream *candidate = format_context->streams[index];
      if ((int)index != stream_index &&
          candidate->codecpar->codec_id == AV_CODEC_ID_AV1 &&
          telosnex_ffmpeg_is_alpha_stream(candidate)) {
        alpha_stream_index = (int)index;
        break;
      }
    }
  }

  codec_context = avcodec_alloc_context3(codec);
  packet = av_packet_alloc();
  frame = av_frame_alloc();
  if (alpha_stream_index >= 0) {
    AVStream *alpha_stream = format_context->streams[alpha_stream_index];
    alpha_codec = avcodec_find_decoder(alpha_stream->codecpar->codec_id);
    if (alpha_codec == NULL) {
      status = TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
      goto cleanup;
    }
    alpha_codec_context = avcodec_alloc_context3(alpha_codec);
    alpha_frame = av_frame_alloc();
  }
  if (codec_context == NULL || packet == NULL || frame == NULL ||
      (alpha_stream_index >= 0 &&
       (alpha_codec_context == NULL || alpha_frame == NULL))) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }
  if (avcodec_parameters_to_context(codec_context, stream->codecpar) < 0) {
    goto cleanup;
  }

  // Bound decompression bombs before the decoder allocates frame storage. The
  // first release keeps this fixed; a future options struct can make it caller
  // configurable without changing the coarse operation.
  codec_context->max_pixels = max_source_pixels;
  codec_context->thread_count = 1;
  if (avcodec_open2(codec_context, codec, NULL) < 0) {
    status = TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
    goto cleanup;
  }
  if (alpha_codec_context != NULL) {
    AVStream *alpha_stream = format_context->streams[alpha_stream_index];
    if (avcodec_parameters_to_context(alpha_codec_context,
                                      alpha_stream->codecpar) < 0) {
      goto cleanup;
    }
    alpha_codec_context->max_pixels = max_source_pixels;
    alpha_codec_context->thread_count = 1;
    if (avcodec_open2(alpha_codec_context, alpha_codec, NULL) < 0) {
      status = TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
      goto cleanup;
    }
  }

  if (telosnex_ffmpeg_receive_first_frames(
          format_context, codec_context, stream_index, frame,
          alpha_codec_context, alpha_stream_index, alpha_frame, packet) < 0) {
    goto cleanup;
  }
  if (frame->width <= 0 || frame->height <= 0 ||
      (int64_t)frame->width * frame->height > max_source_pixels) {
    status = TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
    goto cleanup;
  }

  if (ico_status > 0) {
    int mask_status = telosnex_ffmpeg_ico_alpha_mask(
        input, input_length, &ico_selection, &ico_alpha, &ico_alpha_width,
        &ico_alpha_height);
    if (mask_status == AVERROR(ENOMEM)) {
      status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      goto cleanup;
    }
    if (mask_status < 0) {
      status = TELOSNEX_FFMPEG_ERROR_DECODE;
      goto cleanup;
    }
  }

  uint32_t destination_width = (uint32_t)frame->width;
  uint32_t destination_height = (uint32_t)frame->height;
  if (max_width != 0 || max_height != 0) {
    const uint64_t width_limit = max_width == 0 ? UINT32_MAX : max_width;
    const uint64_t height_limit = max_height == 0 ? UINT32_MAX : max_height;

    if ((uint64_t)frame->width > width_limit ||
        (uint64_t)frame->height > height_limit) {
      if (width_limit * (uint64_t)frame->height <=
          height_limit * (uint64_t)frame->width) {
        destination_width = (uint32_t)width_limit;
        destination_height =
            (uint32_t)(((uint64_t)frame->height * destination_width) /
                       (uint64_t)frame->width);
      } else {
        destination_height = (uint32_t)height_limit;
        destination_width =
            (uint32_t)(((uint64_t)frame->width * destination_height) /
                       (uint64_t)frame->height);
      }
      if (destination_width == 0) destination_width = 1;
      if (destination_height == 0) destination_height = 1;
    }
  }
  if (destination_width > INT_MAX || destination_height > INT_MAX) {
    status = TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
    goto cleanup;
  }

  int rgba_size = 0;
  uint8_t *destination_data[4] = {NULL, NULL, NULL, NULL};
  int destination_linesize[4] = {0, 0, 0, 0};
  int source_full_range = frame->color_range == AVCOL_RANGE_JPEG;
  enum AVPixelFormat source_format = telosnex_ffmpeg_normalize_source_format(
      (enum AVPixelFormat)frame->format, &source_full_range);
  if (box_max_dimension == 0) {
    rgba_size = av_image_get_buffer_size(
        AV_PIX_FMT_RGBA, (int)destination_width, (int)destination_height, 1);
    if (rgba_size < 0) goto cleanup;
    // Cleared, so a pixel that the converter does not write is transparent
    // black, not leftover memory.
    rgba = (uint8_t *)calloc(1, (size_t)rgba_size);
    if (rgba == NULL) {
      status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      goto cleanup;
    }
    if (av_image_fill_arrays(destination_data, destination_linesize, rgba,
                             AV_PIX_FMT_RGBA, (int)destination_width,
                             (int)destination_height, 1) < 0) {
      goto cleanup;
    }

    scale_context = sws_getContext(
        frame->width, frame->height, source_format, (int)destination_width,
        (int)destination_height, AV_PIX_FMT_RGBA,
        TELOSNEX_FFMPEG_YUV_TO_RGBA_FLAGS, NULL, NULL, NULL);
    if (scale_context == NULL ||
        (source_full_range &&
         telosnex_ffmpeg_set_source_full_range(scale_context) < 0) ||
        sws_scale(scale_context, (const uint8_t *const *)frame->data,
                  frame->linesize, 0, frame->height, destination_data,
                  destination_linesize) != (int)destination_height) {
      goto cleanup;
    }
  }

  if (alpha_frame != NULL || ico_alpha != NULL) {
    int alpha_source_width;
    int alpha_source_height;
    enum AVPixelFormat alpha_source_format;
    const uint8_t *alpha_source_data[4] = {NULL, NULL, NULL, NULL};
    int alpha_source_linesize[4] = {0, 0, 0, 0};
    if (alpha_frame != NULL) {
      if (alpha_frame->width <= 0 || alpha_frame->height <= 0 ||
          (int64_t)alpha_frame->width * alpha_frame->height >
              max_source_pixels) {
        goto cleanup;
      }
      alpha_source_width = alpha_frame->width;
      alpha_source_height = alpha_frame->height;
      alpha_source_format = (enum AVPixelFormat)alpha_frame->format;
      for (int index = 0; index < 4; index++) {
        alpha_source_data[index] = alpha_frame->data[index];
        alpha_source_linesize[index] = alpha_frame->linesize[index];
      }
    } else {
      alpha_source_width = (int)ico_alpha_width;
      alpha_source_height = (int)ico_alpha_height;
      alpha_source_format = AV_PIX_FMT_GRAY8;
      alpha_source_data[0] = ico_alpha;
      alpha_source_linesize[0] = (int)ico_alpha_width;
    }

    size_t alpha_size = (size_t)destination_width * destination_height;
    alpha = (uint8_t *)malloc(alpha_size);
    if (alpha == NULL) {
      status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      goto cleanup;
    }
    uint8_t *alpha_data[4] = {alpha, NULL, NULL, NULL};
    int alpha_linesize[4] = {(int)destination_width, 0, 0, 0};
    alpha_scale_context = sws_getContext(
        alpha_source_width, alpha_source_height, alpha_source_format,
        (int)destination_width, (int)destination_height, AV_PIX_FMT_GRAY8,
        SWS_AREA, NULL, NULL, NULL);
    if (alpha_scale_context == NULL ||
        sws_scale(alpha_scale_context, alpha_source_data,
                  alpha_source_linesize, 0, alpha_source_height, alpha_data,
                  alpha_linesize) != (int)destination_height) {
      goto cleanup;
    }
    if (box_max_dimension == 0) {
      for (uint32_t y = 0; y < destination_height; y++) {
        for (uint32_t x = 0; x < destination_width; x++) {
          rgba[(size_t)y * destination_linesize[0] + (size_t)x * 4 + 3] =
              alpha[(size_t)y * destination_width + x];
        }
      }
    }
  }

  if (box_max_dimension != 0) {
    status = telosnex_ffmpeg_box_average_frame_rgba(
        frame, source_format, source_full_range, alpha, box_max_dimension,
        box_alpha_mode, output);
    goto cleanup;
  }

  output->data = rgba;
  output->length = (uint32_t)rgba_size;
  output->width = destination_width;
  output->height = destination_height;
  output->stride = (uint32_t)destination_linesize[0];
  output->pixel_format = TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888;
  rgba = NULL;
  status = TELOSNEX_FFMPEG_OK;

cleanup:
  free(ico_alpha);
  free(alpha);
  free(rgba);
  sws_freeContext(alpha_scale_context);
  sws_freeContext(scale_context);
  av_frame_free(&alpha_frame);
  av_frame_free(&frame);
  av_packet_free(&packet);
  avcodec_free_context(&alpha_codec_context);
  avcodec_free_context(&codec_context);
  avformat_close_input(&format_context);
  if (avio_context != NULL) {
    av_freep(&avio_context->buffer);
    avio_context_free(&avio_context);
  }
  av_free(avio_buffer);
  return status;
#else
  (void)max_width;
  (void)max_height;
  (void)box_max_dimension;
  (void)box_alpha_mode;
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_decode_image_rgba(
    const uint8_t *input, uint32_t input_length, uint32_t max_width,
    uint32_t max_height, telosnex_ffmpeg_image *output) {
  return telosnex_ffmpeg_decode_image_rgba_impl(
      input, input_length, max_width, max_height, 0, 0, output);
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_decode_image_rgba_box_average(
    const uint8_t *input, uint32_t input_length, uint32_t max_dimension,
    uint32_t alpha_mode, telosnex_ffmpeg_image *output) {
  if (output == NULL) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  memset(output, 0, sizeof(*output));
  if (input == NULL || input_length == 0 || max_dimension == 0 ||
      alpha_mode > TELOSNEX_FFMPEG_BOX_ALPHA_OPAQUE_ONLY) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }

  return telosnex_ffmpeg_decode_image_rgba_impl(
      input, input_length, 0, 0, max_dimension, alpha_mode, output);
}

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
static int32_t telosnex_ffmpeg_encode_rgba(
    const uint8_t *rgba, uint32_t width, uint32_t height, uint32_t stride,
    enum AVCodecID codec_id, uint32_t option, uint32_t jpeg_chroma,
    uint32_t jpeg_background_argb, telosnex_ffmpeg_buffer *output) {
  int32_t status = TELOSNEX_FFMPEG_ERROR_ENCODE;
  const AVCodec *codec = NULL;
  AVCodecContext *codec_context = NULL;
  AVFrame *frame = NULL;
  AVPacket *packet = NULL;
  struct SwsContext *scale_context = NULL;
  uint8_t *jpeg_rgb = NULL;
  uint8_t *encoded = NULL;

  codec = avcodec_find_encoder(codec_id);
  if (codec == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
    goto cleanup;
  }
  codec_context = avcodec_alloc_context3(codec);
  frame = av_frame_alloc();
  packet = av_packet_alloc();
  if (codec_context == NULL || frame == NULL || packet == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }

  codec_context->width = (int)width;
  codec_context->height = (int)height;
  codec_context->time_base = (AVRational){1, 1};
  codec_context->thread_count = 1;
  if (codec_id == AV_CODEC_ID_MJPEG) {
    codec_context->pix_fmt = jpeg_chroma == TELOSNEX_FFMPEG_JPEG_CHROMA_444
                                 ? AV_PIX_FMT_YUV444P
                                 : AV_PIX_FMT_YUV420P;
    codec_context->color_range = AVCOL_RANGE_JPEG;
    // FFmpeg's MJPEG encoder uses a 2 (best) to 31 (worst) quantizer. Expose a
    // conventional quality scale while keeping its endpoints reachable.
    int quantizer =
        2 + (int)(((uint64_t)(100 - option) * 29u + 49u) / 99u);
    codec_context->flags |= AV_CODEC_FLAG_QSCALE;
    codec_context->global_quality = FF_QP2LAMBDA * quantizer;
  } else {
    codec_context->pix_fmt = AV_PIX_FMT_RGBA;
    codec_context->compression_level = (int)option;
    // Adaptive row filters are dramatically smaller than unfiltered RGBA for
    // most images and remain lossless. Compression level still controls zlib.
    if (av_opt_set_int(codec_context->priv_data, "pred", 5, 0) < 0) {
      goto cleanup;
    }
  }

  if (avcodec_open2(codec_context, codec, NULL) < 0) {
    status = TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
    goto cleanup;
  }

  frame->format = codec_context->pix_fmt;
  frame->width = codec_context->width;
  frame->height = codec_context->height;
  frame->color_range = codec_context->color_range;
  frame->quality = codec_context->global_quality;
  frame->pts = 0;
  if (av_frame_get_buffer(frame, 32) < 0) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }

  enum AVPixelFormat source_format = AV_PIX_FMT_RGBA;
  const uint8_t *source_data[4] = {rgba, NULL, NULL, NULL};
  int source_linesize[4] = {(int)stride, 0, 0, 0};
  if (codec_id == AV_CODEC_ID_MJPEG) {
    size_t rgb_stride = (size_t)width * 3u;
    jpeg_rgb = (uint8_t *)malloc(rgb_stride * height);
    if (jpeg_rgb == NULL) {
      status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      goto cleanup;
    }
    const uint32_t background[3] = {
        (jpeg_background_argb >> 16) & 0xffu,
        (jpeg_background_argb >> 8) & 0xffu,
        jpeg_background_argb & 0xffu,
    };
    for (uint32_t y = 0; y < height; y++) {
      const uint8_t *source_row = rgba + (size_t)y * stride;
      uint8_t *destination_row = jpeg_rgb + (size_t)y * rgb_stride;
      for (uint32_t x = 0; x < width; x++) {
        uint32_t alpha = source_row[(size_t)x * 4u + 3u];
        for (uint32_t channel = 0; channel < 3; channel++) {
          uint32_t color = source_row[(size_t)x * 4u + channel];
          destination_row[(size_t)x * 3u + channel] = (uint8_t)(
              (color * alpha + background[channel] * (255u - alpha) + 127u) /
              255u);
        }
      }
    }
    source_format = AV_PIX_FMT_RGB24;
    source_data[0] = jpeg_rgb;
    source_linesize[0] = (int)rgb_stride;
  }
  scale_context = sws_getContext(
      (int)width, (int)height, source_format, (int)width, (int)height,
      codec_context->pix_fmt, SWS_BILINEAR, NULL, NULL, NULL);
  if (scale_context != NULL && codec_id == AV_CODEC_ID_MJPEG) {
    const int *coefficients = sws_getCoefficients(SWS_CS_ITU601);
    if (sws_setColorspaceDetails(scale_context, coefficients, 1, coefficients,
                                 1, 0, 1 << 16, 1 << 16) < 0) {
      goto cleanup;
    }
  }
  if (scale_context == NULL ||
      sws_scale(scale_context, source_data, source_linesize, 0, (int)height,
                frame->data, frame->linesize) != (int)height) {
    goto cleanup;
  }

  int result = avcodec_send_frame(codec_context, frame);
  if (result < 0) goto cleanup;
  result = avcodec_receive_packet(codec_context, packet);
  if (result == AVERROR(EAGAIN)) {
    result = avcodec_send_frame(codec_context, NULL);
    if (result < 0 && result != AVERROR_EOF) goto cleanup;
    result = avcodec_receive_packet(codec_context, packet);
  }
  if (result < 0 || packet->size <= 0) goto cleanup;

  encoded = (uint8_t *)malloc((size_t)packet->size);
  if (encoded == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    goto cleanup;
  }
  memcpy(encoded, packet->data, (size_t)packet->size);
  output->data = encoded;
  output->length = (uint32_t)packet->size;
  encoded = NULL;
  status = TELOSNEX_FFMPEG_OK;

cleanup:
  free(encoded);
  free(jpeg_rgb);
  sws_freeContext(scale_context);
  av_packet_free(&packet);
  av_frame_free(&frame);
  avcodec_free_context(&codec_context);
  return status;
}
#endif

static int32_t telosnex_ffmpeg_validate_encode_arguments(
    const uint8_t *rgba, uint32_t rgba_length, uint32_t width,
    uint32_t height, uint32_t stride, uint32_t option, uint32_t option_min,
    uint32_t option_max, telosnex_ffmpeg_buffer *output) {
  const uint64_t max_source_pixels = 100000000;
  if (output == NULL) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  memset(output, 0, sizeof(*output));
  if (rgba == NULL || width == 0 || height == 0 || width > INT_MAX ||
      height > INT_MAX || stride > INT_MAX ||
      (uint64_t)width * height > max_source_pixels ||
      (uint64_t)width * 4u > stride ||
      (uint64_t)stride * height > rgba_length || option < option_min ||
      option > option_max) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  return TELOSNEX_FFMPEG_OK;
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_encode_jpeg_rgba(
    const uint8_t *rgba, uint32_t rgba_length, uint32_t width,
    uint32_t height, uint32_t stride, uint32_t quality, uint32_t chroma,
    uint32_t background_argb, telosnex_ffmpeg_buffer *output) {
  int32_t status = telosnex_ffmpeg_validate_encode_arguments(
      rgba, rgba_length, width, height, stride, quality, 1, 100, output);
  if (status != TELOSNEX_FFMPEG_OK) return status;
  if (chroma > TELOSNEX_FFMPEG_JPEG_CHROMA_444) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_prepare_ffmpeg();
  return telosnex_ffmpeg_encode_rgba(rgba, width, height, stride,
                                 AV_CODEC_ID_MJPEG, quality, chroma,
                                 background_argb, output);
#else
  (void)background_argb;
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_encode_png_rgba(
    const uint8_t *rgba, uint32_t rgba_length, uint32_t width,
    uint32_t height, uint32_t stride, uint32_t compression_level,
    telosnex_ffmpeg_buffer *output) {
  int32_t status = telosnex_ffmpeg_validate_encode_arguments(
      rgba, rgba_length, width, height, stride, compression_level, 0, 9,
      output);
  if (status != TELOSNEX_FFMPEG_OK) return status;
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_prepare_ffmpeg();
  return telosnex_ffmpeg_encode_rgba(rgba, width, height, stride, AV_CODEC_ID_PNG,
                                 compression_level, 0, 0, output);
#else
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
static int32_t telosnex_ffmpeg_orient_rgba(telosnex_ffmpeg_image *image,
                                       uint32_t orientation) {
  if (orientation == TELOSNEX_FFMPEG_ORIENTATION_NORMAL) return TELOSNEX_FFMPEG_OK;
  uint32_t source_width = image->width;
  uint32_t source_height = image->height;
  uint32_t width = orientation >= 5 ? source_height : source_width;
  uint32_t height = orientation >= 5 ? source_width : source_height;
  size_t length = (size_t)width * height * 4u;
  uint8_t *data = (uint8_t *)malloc(length);
  if (data == NULL) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  for (uint32_t y = 0; y < height; y++) {
    for (uint32_t x = 0; x < width; x++) {
      uint32_t source_x;
      uint32_t source_y;
      switch (orientation) {
        case TELOSNEX_FFMPEG_ORIENTATION_FLIP_HORIZONTAL:
          source_x = source_width - 1 - x;
          source_y = y;
          break;
        case TELOSNEX_FFMPEG_ORIENTATION_ROTATE_180:
          source_x = source_width - 1 - x;
          source_y = source_height - 1 - y;
          break;
        case TELOSNEX_FFMPEG_ORIENTATION_FLIP_VERTICAL:
          source_x = x;
          source_y = source_height - 1 - y;
          break;
        case TELOSNEX_FFMPEG_ORIENTATION_TRANSPOSE:
          source_x = y;
          source_y = x;
          break;
        case TELOSNEX_FFMPEG_ORIENTATION_ROTATE_90:
          source_x = y;
          source_y = source_height - 1 - x;
          break;
        case TELOSNEX_FFMPEG_ORIENTATION_TRANSVERSE:
          source_x = source_width - 1 - y;
          source_y = source_height - 1 - x;
          break;
        case TELOSNEX_FFMPEG_ORIENTATION_ROTATE_270:
          source_x = source_width - 1 - y;
          source_y = x;
          break;
        default:
          free(data);
          return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
      }
      memcpy(data + ((size_t)y * width + x) * 4u,
             image->data + (size_t)source_y * image->stride +
                 (size_t)source_x * 4u,
             4);
    }
  }
  free(image->data);
  image->data = data;
  image->length = (uint32_t)length;
  image->width = width;
  image->height = height;
  image->stride = width * 4u;
  return TELOSNEX_FFMPEG_OK;
}

static int32_t telosnex_ffmpeg_crop_rgba(telosnex_ffmpeg_image *image, uint32_t x,
                                     uint32_t y, uint32_t width,
                                     uint32_t height) {
  if (width == 0 && height == 0) return TELOSNEX_FFMPEG_OK;
  if (width == 0 || height == 0 || x > image->width || y > image->height ||
      width > image->width - x || height > image->height - y) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  if (x == 0 && y == 0 && width == image->width && height == image->height) {
    return TELOSNEX_FFMPEG_OK;
  }
  size_t stride = (size_t)width * 4u;
  size_t length = stride * height;
  uint8_t *data = (uint8_t *)malloc(length);
  if (data == NULL) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  for (uint32_t row = 0; row < height; row++) {
    memcpy(data + (size_t)row * stride,
           image->data + (size_t)(y + row) * image->stride + (size_t)x * 4u,
           stride);
  }
  free(image->data);
  image->data = data;
  image->length = (uint32_t)length;
  image->width = width;
  image->height = height;
  image->stride = (uint32_t)stride;
  return TELOSNEX_FFMPEG_OK;
}

static int32_t telosnex_ffmpeg_fill_rgba(telosnex_ffmpeg_image *image, uint32_t x,
                                     uint32_t y, uint32_t width,
                                     uint32_t height, uint32_t color_argb) {
  if (width == 0 && height == 0) return TELOSNEX_FFMPEG_OK;
  if (width == 0 || height == 0 || x > image->width || y > image->height ||
      width > image->width - x || height > image->height - y) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  const uint8_t color[4] = {
      (uint8_t)((color_argb >> 16) & 0xffu),
      (uint8_t)((color_argb >> 8) & 0xffu),
      (uint8_t)(color_argb & 0xffu),
      (uint8_t)((color_argb >> 24) & 0xffu),
  };
  for (uint32_t row = y; row < y + height; row++) {
    uint8_t *pixel = image->data + (size_t)row * image->stride +
                     (size_t)x * 4u;
    for (uint32_t column = 0; column < width; column++, pixel += 4) {
      memcpy(pixel, color, sizeof(color));
    }
  }
  return TELOSNEX_FFMPEG_OK;
}

// Straight-alpha composition onto an opaque color, rounded to the nearest byte.
static void telosnex_ffmpeg_flatten_rgba(telosnex_ffmpeg_image *image,
                                         uint32_t color_argb) {
  const uint32_t color[3] = {(color_argb >> 16) & 0xffu,
                             (color_argb >> 8) & 0xffu, color_argb & 0xffu};
  for (uint32_t row = 0; row < image->height; row++) {
    uint8_t *pixel = image->data + (size_t)row * image->stride;
    for (uint32_t x = 0; x < image->width; x++, pixel += 4) {
      const uint32_t alpha = pixel[3];
      if (alpha == 255) continue;
      for (int channel = 0; channel < 3; channel++) {
        pixel[channel] = (uint8_t)((pixel[channel] * alpha +
                                    color[channel] * (255u - alpha) + 127u) /
                                   255u);
      }
      pixel[3] = 255;
    }
  }
}

static int telosnex_ffmpeg_scale_flags(uint32_t filter) {
  static const int filters[] = {SWS_AREA, SWS_BILINEAR, SWS_BICUBIC,
                                SWS_LANCZOS};
  // Full-resolution chroma and accurate rounding: without them swscale
  // halves the horizontal color resolution of packed RGB while it scales.
  return filters[filter] | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INP |
         SWS_FULL_CHR_H_INT;
}

static int32_t telosnex_ffmpeg_fit_rgba(telosnex_ffmpeg_image *image,
                                    uint32_t max_width,
                                    uint32_t max_height, uint32_t filter,
                                    int exact) {
  uint32_t width = image->width;
  uint32_t height = image->height;
  uint64_t width_limit = max_width == 0 ? UINT32_MAX : max_width;
  uint64_t height_limit = max_height == 0 ? UINT32_MAX : max_height;
  if (exact ? width == max_width && height == max_height
            : width <= width_limit && height <= height_limit) {
    return TELOSNEX_FFMPEG_OK;
  }
  uint32_t destination_width;
  uint32_t destination_height;
  if (exact) {
    destination_width = max_width;
    destination_height = max_height;
  } else if (width_limit * height <= height_limit * width) {
    destination_width = (uint32_t)width_limit;
    destination_height =
        (uint32_t)(((uint64_t)height * destination_width) / width);
  } else {
    destination_height = (uint32_t)height_limit;
    destination_width =
        (uint32_t)(((uint64_t)width * destination_height) / height);
  }
  if (destination_width == 0) destination_width = 1;
  if (destination_height == 0) destination_height = 1;
  if (destination_width > INT_MAX || destination_height > INT_MAX) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  size_t length = (size_t)destination_width * destination_height * 4u;
  uint8_t *data = (uint8_t *)malloc(length);
  if (data == NULL) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  uint8_t *destination_data[4] = {data, NULL, NULL, NULL};
  int destination_linesize[4] = {(int)destination_width * 4, 0, 0, 0};
  const uint8_t *source_data[4] = {image->data, NULL, NULL, NULL};
  int source_linesize[4] = {(int)image->stride, 0, 0, 0};
  // The area filter keeps its original flags, so its output does not change.
  int flags = filter == TELOSNEX_FFMPEG_SCALE_FILTER_AREA
                  ? SWS_AREA
                  : telosnex_ffmpeg_scale_flags(filter);
  struct SwsContext *context = sws_getContext(
      (int)width, (int)height, AV_PIX_FMT_RGBA, (int)destination_width,
      (int)destination_height, AV_PIX_FMT_RGBA, flags, NULL, NULL, NULL);
  if (context == NULL ||
      sws_scale(context, source_data, source_linesize, 0, (int)height,
                destination_data, destination_linesize) !=
          (int)destination_height) {
    sws_freeContext(context);
    free(data);
    return TELOSNEX_FFMPEG_ERROR_ENCODE;
  }
  sws_freeContext(context);
  free(image->data);
  image->data = data;
  image->length = (uint32_t)length;
  image->width = destination_width;
  image->height = destination_height;
  image->stride = destination_width * 4u;
  return TELOSNEX_FFMPEG_OK;
}
#endif

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_transcode_image(
    const uint8_t *input, uint32_t input_length,
    const telosnex_ffmpeg_transcode_options *options,
    telosnex_ffmpeg_encoded_image *output) {
  if (output == NULL) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  memset(output, 0, sizeof(*output));
  if (input == NULL || input_length == 0 || options == NULL) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  if ((options->output_format != TELOSNEX_FFMPEG_IMAGE_FORMAT_JPEG &&
       options->output_format != TELOSNEX_FFMPEG_IMAGE_FORMAT_PNG) ||
      options->apply_orientation > 1 ||
      options->passthrough_if_unchanged > 1 ||
      ((options->crop_width == 0) != (options->crop_height == 0)) ||
      ((options->fill_width == 0) != (options->fill_height == 0)) ||
      options->jpeg_quality < 1 || options->jpeg_quality > 100 ||
      options->jpeg_chroma > TELOSNEX_FFMPEG_JPEG_CHROMA_444 ||
      options->png_compression_level > 9 ||
      options->scale_filter > TELOSNEX_FFMPEG_SCALE_FILTER_LANCZOS ||
      options->flatten > 1 || options->exact_size > 1 ||
      (options->exact_size &&
       (options->max_width == 0 || options->max_height == 0 ||
        (uint64_t)options->max_width * options->max_height > 100000000u))) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  int32_t status;
  telosnex_ffmpeg_image_info info;
  telosnex_ffmpeg_image decoded;
  telosnex_ffmpeg_buffer encoded;
  memset(&decoded, 0, sizeof(decoded));
  memset(&encoded, 0, sizeof(encoded));

  status = telosnex_ffmpeg_probe_image(input, input_length, &info);
  if (status != TELOSNEX_FFMPEG_OK) goto cleanup;
  uint32_t source_width =
      options->apply_orientation ? info.display_width : info.width;
  uint32_t source_height =
      options->apply_orientation ? info.display_height : info.height;
  int no_crop = options->crop_width == 0;
  int no_fill = options->fill_width == 0;
  int no_resize =
      options->exact_size
          ? source_width == options->max_width &&
                source_height == options->max_height
          : (options->max_width == 0 || source_width <= options->max_width) &&
                (options->max_height == 0 ||
                 source_height <= options->max_height);
  int orientation_unchanged =
      !options->apply_orientation ||
      info.orientation == TELOSNEX_FFMPEG_ORIENTATION_NORMAL;
  if (options->passthrough_if_unchanged && no_crop && no_fill && no_resize &&
      orientation_unchanged && (!options->flatten || info.has_alpha == 0) &&
      info.format == options->output_format) {
    uint8_t *copy = (uint8_t *)malloc(input_length);
    if (copy == NULL) {
      status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      goto cleanup;
    }
    memcpy(copy, input, input_length);
    output->data = copy;
    output->length = input_length;
    output->width = info.width;
    output->height = info.height;
    output->format = info.format;
    status = TELOSNEX_FFMPEG_OK;
    goto cleanup;
  }

  status = telosnex_ffmpeg_decode_image_rgba(input, input_length, 0, 0, &decoded);
  if (status != TELOSNEX_FFMPEG_OK) goto cleanup;
  if (options->apply_orientation) {
    status = telosnex_ffmpeg_orient_rgba(&decoded, info.orientation);
    if (status != TELOSNEX_FFMPEG_OK) goto cleanup;
  }
  status = telosnex_ffmpeg_fill_rgba(
      &decoded, options->fill_x, options->fill_y, options->fill_width,
      options->fill_height, options->fill_argb);
  if (status != TELOSNEX_FFMPEG_OK) goto cleanup;
  status = telosnex_ffmpeg_crop_rgba(
      &decoded, options->crop_x, options->crop_y, options->crop_width,
      options->crop_height);
  if (status != TELOSNEX_FFMPEG_OK) goto cleanup;
  if (options->flatten) {
    telosnex_ffmpeg_flatten_rgba(&decoded, options->background_argb);
  }
  status = telosnex_ffmpeg_fit_rgba(&decoded, options->max_width,
                                options->max_height, options->scale_filter,
                                (int)options->exact_size);
  if (status != TELOSNEX_FFMPEG_OK) goto cleanup;

  if (options->output_format == TELOSNEX_FFMPEG_IMAGE_FORMAT_JPEG) {
    status = telosnex_ffmpeg_encode_jpeg_rgba(
        decoded.data, decoded.length, decoded.width, decoded.height,
        decoded.stride, options->jpeg_quality, options->jpeg_chroma,
        options->jpeg_background_argb, &encoded);
  } else {
    status = telosnex_ffmpeg_encode_png_rgba(
        decoded.data, decoded.length, decoded.width, decoded.height,
        decoded.stride, options->png_compression_level, &encoded);
  }
  if (status != TELOSNEX_FFMPEG_OK) goto cleanup;
  output->data = encoded.data;
  output->length = encoded.length;
  output->width = decoded.width;
  output->height = decoded.height;
  output->format = options->output_format;
  encoded.data = NULL;
  encoded.length = 0;
  status = TELOSNEX_FFMPEG_OK;

cleanup:
  telosnex_ffmpeg_buffer_release(&encoded);
  telosnex_ffmpeg_image_release(&decoded);
  return status;
#else
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_scale_rgba(
    const uint8_t *rgba, uint32_t rgba_length, uint32_t width,
    uint32_t height, uint32_t stride, uint32_t crop_x, uint32_t crop_y,
    uint32_t crop_width, uint32_t crop_height, uint32_t output_width,
    uint32_t output_height, uint32_t filter, telosnex_ffmpeg_image *output) {
  const uint64_t max_pixels = 100000000;
  if (output == NULL) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  memset(output, 0, sizeof(*output));
  if (rgba == NULL || width == 0 || height == 0 || width > INT_MAX ||
      height > INT_MAX || stride > INT_MAX ||
      (uint64_t)width * height > max_pixels ||
      (uint64_t)width * 4u > stride ||
      (uint64_t)stride * height > rgba_length || output_width == 0 ||
      output_height == 0 || output_width > INT_MAX / 4 ||
      output_height > INT_MAX ||
      (uint64_t)output_width * output_height > max_pixels ||
      filter > TELOSNEX_FFMPEG_SCALE_FILTER_LANCZOS) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  if (crop_width == 0 && crop_height == 0) {
    if (crop_x != 0 || crop_y != 0) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
    crop_width = width;
    crop_height = height;
  }
  if (crop_width == 0 || crop_height == 0 || crop_x > width ||
      crop_y > height || crop_width > width - crop_x ||
      crop_height > height - crop_y) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_prepare_ffmpeg();
  size_t output_stride = (size_t)output_width * 4u;
  size_t length = output_stride * output_height;
  uint8_t *data = (uint8_t *)malloc(length);
  if (data == NULL) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  const uint8_t *origin =
      rgba + (size_t)crop_y * stride + (size_t)crop_x * 4u;
  if (crop_width == output_width && crop_height == output_height) {
    for (uint32_t row = 0; row < output_height; row++) {
      memcpy(data + (size_t)row * output_stride,
             origin + (size_t)row * stride, output_stride);
    }
  } else {
    int flags = telosnex_ffmpeg_scale_flags(filter);
    struct SwsContext *context = sws_getContext(
        (int)crop_width, (int)crop_height, AV_PIX_FMT_RGBA, (int)output_width,
        (int)output_height, AV_PIX_FMT_RGBA, flags, NULL, NULL, NULL);
    const uint8_t *source_data[4] = {origin, NULL, NULL, NULL};
    int source_linesize[4] = {(int)stride, 0, 0, 0};
    uint8_t *destination_data[4] = {data, NULL, NULL, NULL};
    int destination_linesize[4] = {(int)output_stride, 0, 0, 0};
    if (context == NULL ||
        sws_scale(context, source_data, source_linesize, 0, (int)crop_height,
                  destination_data, destination_linesize) !=
            (int)output_height) {
      sws_freeContext(context);
      free(data);
      return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
    }
    sws_freeContext(context);
  }
  output->data = data;
  output->length = (uint32_t)length;
  output->width = output_width;
  output->height = output_height;
  output->stride = (uint32_t)output_stride;
  output->pixel_format = TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888;
  return TELOSNEX_FFMPEG_OK;
#else
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)

// Growing output of the audio decoder. limit is the most bytes it may hold.
typedef struct telosnex_ffmpeg_pcm_output {
  uint8_t *data;
  size_t length;
  size_t capacity;
  size_t limit;
  int truncated;
} telosnex_ffmpeg_pcm_output;

static uint32_t telosnex_ffmpeg_audio_codec_for(enum AVCodecID codec_id) {
  switch (codec_id) {
    case AV_CODEC_ID_AAC:
      return TELOSNEX_FFMPEG_AUDIO_CODEC_AAC;
    case AV_CODEC_ID_MP3:
      return TELOSNEX_FFMPEG_AUDIO_CODEC_MP3;
    case AV_CODEC_ID_OPUS:
      return TELOSNEX_FFMPEG_AUDIO_CODEC_OPUS;
    case AV_CODEC_ID_VORBIS:
      return TELOSNEX_FFMPEG_AUDIO_CODEC_VORBIS;
    case AV_CODEC_ID_FLAC:
      return TELOSNEX_FFMPEG_AUDIO_CODEC_FLAC;
    case AV_CODEC_ID_ALAC:
      return TELOSNEX_FFMPEG_AUDIO_CODEC_ALAC;
    default: {
      const AVCodecDescriptor *descriptor = avcodec_descriptor_get(codec_id);
      if (descriptor != NULL && strncmp(descriptor->name, "pcm_", 4) == 0) {
        return TELOSNEX_FFMPEG_AUDIO_CODEC_PCM;
      }
      return TELOSNEX_FFMPEG_AUDIO_CODEC_UNKNOWN;
    }
  }
}

// Reads bits of an MPEG-4 AudioSpecificConfig.
typedef struct telosnex_ffmpeg_bit_reader {
  const uint8_t *data;
  size_t length;
  size_t position;
} telosnex_ffmpeg_bit_reader;

// Returns -1 past the end.
static int64_t telosnex_ffmpeg_read_bits(telosnex_ffmpeg_bit_reader *reader,
                                         int count) {
  int64_t value = 0;
  for (int i = 0; i < count; i++) {
    if (reader->position >= reader->length * 8) return -1;
    size_t byte = reader->position / 8;
    int bit = 7 - (int)(reader->position % 8);
    value = (value << 1) | ((reader->data[byte] >> bit) & 1);
    reader->position++;
  }
  return value;
}

static int64_t telosnex_ffmpeg_read_object_type(
    telosnex_ffmpeg_bit_reader *reader) {
  int64_t type = telosnex_ffmpeg_read_bits(reader, 5);
  if (type != 31) return type;
  int64_t extension = telosnex_ffmpeg_read_bits(reader, 6);
  return extension < 0 ? -1 : 32 + extension;
}

static int telosnex_ffmpeg_skip_sampling_frequency(
    telosnex_ffmpeg_bit_reader *reader) {
  int64_t index = telosnex_ffmpeg_read_bits(reader, 4);
  if (index < 0) return -1;
  if (index == 15 && telosnex_ffmpeg_read_bits(reader, 24) < 0) return -1;
  return 0;
}

// Whether fdk-aac-free may decode an AAC stream with this
// AudioSpecificConfig: AAC-LC (object type 2), or HE-AAC (5) and HE-AAC v2
// (29) whose core is AAC-LC. An ADTS stream has no AudioSpecificConfig; fdk
// checks its profile. The fork keeps parts of its removed xHE-AAC (42) code
// and crashes on such a stream, and its ER, LD and ELD paths (17, 23, 39)
// have no tests here, so they are refused.
static int telosnex_ffmpeg_is_decodable_aac(const uint8_t *config,
                                            int config_size) {
  if (config == NULL || config_size <= 0) return 1;
  telosnex_ffmpeg_bit_reader reader = {config, (size_t)config_size, 0};
  int64_t type = telosnex_ffmpeg_read_object_type(&reader);
  if (type == 2) return 1;
  if (type != 5 && type != 29) return 0;
  if (telosnex_ffmpeg_skip_sampling_frequency(&reader) < 0 ||
      telosnex_ffmpeg_read_bits(&reader, 4) < 0 ||
      telosnex_ffmpeg_skip_sampling_frequency(&reader) < 0) {
    return 0;
  }
  return telosnex_ffmpeg_read_object_type(&reader) == 2;
}

// Makes room for [bytes] more bytes, at most up to the limit. Returns the
// number of bytes that fit, or -1 when out of memory.
static int64_t telosnex_ffmpeg_pcm_reserve(telosnex_ffmpeg_pcm_output *output,
                                           size_t bytes) {
  size_t room = output->limit - output->length;
  if (bytes > room) bytes = room;
  if (output->length + bytes <= output->capacity) return (int64_t)bytes;
  size_t capacity = output->capacity == 0 ? 1u << 20 : output->capacity;
  while (capacity < output->length + bytes) {
    capacity = capacity > SIZE_MAX / 2 ? SIZE_MAX : capacity * 2;
  }
  if (capacity > output->limit) capacity = output->limit;
  uint8_t *data = (uint8_t *)realloc(output->data, capacity);
  if (data == NULL) return -1;
  output->data = data;
  output->capacity = capacity;
  return (int64_t)bytes;
}

// Converts [frame] (or flushes the resampler when [frame] is NULL) and
// appends the result. Returns a status.
static int32_t telosnex_ffmpeg_pcm_append(telosnex_ffmpeg_pcm_output *output,
                                          SwrContext *resampler,
                                          const AVFrame *frame,
                                          uint32_t channels) {
  if (output->truncated) return TELOSNEX_FFMPEG_OK;
  const size_t frame_bytes = (size_t)channels * 2;
  int in_samples = frame == NULL ? 0 : frame->nb_samples;
  int out_samples = swr_get_out_samples(resampler, in_samples);
  if (out_samples < 0) return TELOSNEX_FFMPEG_ERROR_DECODE;
  if (out_samples == 0) return TELOSNEX_FFMPEG_OK;
  int64_t room = telosnex_ffmpeg_pcm_reserve(output,
                                             (size_t)out_samples * frame_bytes);
  if (room < 0) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  int capacity = (int)((size_t)room / frame_bytes);
  if (capacity == 0) {
    output->truncated = 1;
    return TELOSNEX_FFMPEG_OK;
  }
  uint8_t *destination = output->data + output->length;
  int converted = swr_convert(
      resampler, &destination, capacity,
      frame == NULL ? NULL : (const uint8_t **)frame->extended_data,
      in_samples);
  if (converted < 0) return TELOSNEX_FFMPEG_ERROR_DECODE;
  output->length += (size_t)converted * frame_bytes;
  // swr_get_out_samples is an upper bound. The output is cut only if the
  // converter filled all the room that was left.
  if (capacity < out_samples && converted == capacity) output->truncated = 1;
  return TELOSNEX_FFMPEG_OK;
}

#endif

#if defined(TELOSNEX_FFMPEG_FILE_INPUT)
// Give FFmpeg a seekable AVIOContext, never a URL. This keeps its protocols
// disabled and avoids both the memory copy and the uint32 input length.
typedef struct telosnex_ffmpeg_file_input {
  int fd;
  int64_t size;
  int64_t position;
  int failed;
} telosnex_ffmpeg_file_input;

#if defined(_WIN32)
#define tn_close _close
#define tn_read _read
#define tn_seek _lseeki64
#else
#define tn_close close
#define tn_read read
#if defined(__ANDROID__) && !defined(__LP64__)
#define tn_seek lseek64
#else
#define tn_seek lseek
#endif
#endif

static int telosnex_ffmpeg_open_file(telosnex_ffmpeg_file_input *file,
                                     const char *path) {
#if defined(_WIN32)
  int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
                                   NULL, 0);
  if (length == 0) return TELOSNEX_FFMPEG_ERROR_FILE_IO;
  wchar_t *wide = calloc((size_t)length, sizeof(wchar_t));
  if (wide == NULL) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  int fd = -1;
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, length)) {
    fd = _wopen(wide, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
  }
  free(wide);
  if (fd < 0) return TELOSNEX_FFMPEG_ERROR_FILE_IO;
  struct _stat64 st;
  int regular = _fstat64(fd, &st) == 0 && (st.st_mode & _S_IFMT) == _S_IFREG;
#else
  // Never block on a pipe. The caller resolves symlinks before opening.
  int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) return TELOSNEX_FFMPEG_ERROR_FILE_IO;
#if defined(__ANDROID__) && !defined(__LP64__)
  struct stat64 st;
  int regular = fstat64(fd, &st) == 0 && S_ISREG(st.st_mode);
#else
  struct stat st;
  int regular = fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
#endif
#endif
  if (!regular || st.st_size < 0) {
    tn_close(fd);
    return TELOSNEX_FFMPEG_ERROR_FILE_IO;
  }
  file->fd = fd;
  file->size = st.st_size;
  return TELOSNEX_FFMPEG_OK;
}

static int telosnex_ffmpeg_read_file(void *opaque, uint8_t *buffer, int size) {
  telosnex_ffmpeg_file_input *file = opaque;
  int64_t remaining = file->size - file->position;
  if (remaining == 0) return AVERROR_EOF;
  if (remaining < size) size = (int)remaining;
  int count;
  do {
    count = (int)tn_read(file->fd, buffer, size);
  } while (count < 0 && errno == EINTR);
  if (count <= 0) {
    // An early EOF (file truncated mid-read) is not a complete recording.
    file->failed = 1;
    return AVERROR(EIO);
  }
  file->position += count;
  return count;
}

static int64_t telosnex_ffmpeg_seek_file(void *opaque, int64_t offset,
                                          int whence) {
  telosnex_ffmpeg_file_input *file = opaque;
  if (whence & AVSEEK_SIZE) return file->size;
  int64_t base;
  switch (whence & ~AVSEEK_FORCE) {
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = file->position; break;
    case SEEK_END: base = file->size; break;
    default: return AVERROR(EINVAL);
  }
  if (offset < -base || offset > file->size - base) return AVERROR(EINVAL);
  int64_t position = base + offset;
  if (tn_seek(file->fd, position, SEEK_SET) != position) {
    file->failed = 1;
    return AVERROR(EIO);
  }
  file->position = position;
  return position;
}
#endif

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
typedef struct telosnex_ffmpeg_packet_entry {
  uint32_t offset;
  uint32_t size;
} telosnex_ffmpeg_packet_entry;
#endif

// The state of one audio decode: telosnex_ffmpeg_decode_audio_pcm16 runs one
// from start to end, telosnex_ffmpeg_audio_decoder_read a piece at a time.
struct telosnex_ffmpeg_audio_decoder {
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_memory_input memory_input;
#if defined(TELOSNEX_FFMPEG_FILE_INPUT)
  telosnex_ffmpeg_file_input file;
  int has_file;
#endif
  AVIOContext *avio_context;
  AVFormatContext *format_context;
  AVCodecContext *codec_context;
  AVPacket *packet;
  AVFrame *frame;
  SwrContext *resampler;
  AVChannelLayout output_layout;
  // The input of the resampler. A frame with other parameters flushes it and
  // starts a new one, as HE-AAC streams and chained Ogg files can change.
  AVChannelLayout resampler_layout;
  int resampler_rate;
  int resampler_format;
  int stream_index;
  int frames_decoded;
  // 1 once the decoder returned its last frame.
  int draining;
  int decoded_all;
  // 1 once the resampler is flushed: the output is complete.
  int finished;
  // Output that a read did not hand out yet.
  telosnex_ffmpeg_pcm_output pending;
  // Seekable decoders: every packet of the input, in order. Each one decodes
  // to packet_samples samples; the encoder's padding is cut from both ends.
  struct telosnex_ffmpeg_packet_entry *packets;
  uint32_t packet_count;
  uint32_t packet_samples;
  uint32_t next_packet;
  int64_t raw_position;  // the next source sample for the resampler
  int64_t raw_start;     // the first source sample of the output
  int64_t raw_end;
  uint32_t input_rate;
  uint32_t total_frames;
  uint32_t position;     // the output frame of the next read
  uint32_t drop_frames;  // output frames to drop before the position
#endif
  uint32_t sample_rate;
  uint32_t channels;
  uint32_t codec;
  uint32_t source_sample_rate;
  uint32_t source_channels;
  uint32_t duration_ms;
  // 1 after a failed read: only release is allowed.
  int failed;
};

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)

static void telosnex_ffmpeg_audio_decoder_close(
    telosnex_ffmpeg_audio_decoder *decoder) {
  free(decoder->pending.data);
  decoder->pending.data = NULL;
  free(decoder->packets);
  decoder->packets = NULL;
  swr_free(&decoder->resampler);
  av_channel_layout_uninit(&decoder->resampler_layout);
  av_channel_layout_uninit(&decoder->output_layout);
  av_frame_free(&decoder->frame);
  av_packet_free(&decoder->packet);
  avcodec_free_context(&decoder->codec_context);
  if (decoder->format_context != NULL) {
    avformat_close_input(&decoder->format_context);
  }
  if (decoder->avio_context != NULL) {
    av_freep(&decoder->avio_context->buffer);
    avio_context_free(&decoder->avio_context);
  }
#if defined(TELOSNEX_FFMPEG_FILE_INPUT)
  if (decoder->has_file) tn_close(decoder->file.fd);
#endif
}

// Opens the first audio stream of input. On failure the caller closes the
// decoder; decoder->codec is set when the codec is known.
static int32_t telosnex_ffmpeg_audio_decoder_start(
    telosnex_ffmpeg_audio_decoder *decoder,
    const uint8_t *input,
    uint32_t input_length,
    uint32_t sample_rate,
    uint32_t channels) {
  telosnex_ffmpeg_prepare_ffmpeg();
  int avio_buffer_size = 4096;
  void *opaque = &decoder->memory_input;
  int (*read_input)(void *, uint8_t *, int) = telosnex_ffmpeg_read_memory;
  int64_t (*seek_input)(void *, int64_t, int) = telosnex_ffmpeg_seek_memory;
#if defined(TELOSNEX_FFMPEG_FILE_INPUT)
  if (decoder->has_file) {
    avio_buffer_size = 64 * 1024;
    opaque = &decoder->file;
    read_input = telosnex_ffmpeg_read_file;
    seek_input = telosnex_ffmpeg_seek_file;
  }
#endif
  decoder->sample_rate = sample_rate;
  decoder->channels = channels;
  decoder->resampler_format = AV_SAMPLE_FMT_NONE;
  decoder->memory_input =
      (telosnex_ffmpeg_memory_input){input, input_length, 0};
  av_channel_layout_default(&decoder->output_layout, (int)channels);
  const size_t frame_bytes = (size_t)channels * 2;
  decoder->pending.limit =
      (size_t)UINT32_MAX - ((size_t)UINT32_MAX % frame_bytes);

  uint8_t *avio_buffer = (uint8_t *)av_malloc((size_t)avio_buffer_size);
  if (avio_buffer == NULL) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  decoder->avio_context = avio_alloc_context(
      avio_buffer, avio_buffer_size, 0, opaque, read_input, NULL, seek_input);
  if (decoder->avio_context == NULL) {
    av_free(avio_buffer);
    return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  }

  AVFormatContext *format_context = avformat_alloc_context();
  if (format_context == NULL) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  format_context->pb = decoder->avio_context;
  format_context->flags |= AVFMT_FLAG_CUSTOM_IO;
  // avformat_open_input frees the context when it fails.
  if (avformat_open_input(&format_context, NULL, NULL, NULL) < 0) {
    return TELOSNEX_FFMPEG_ERROR_NOT_AUDIO;
  }
  decoder->format_context = format_context;
  // Before avformat_find_stream_info, which opens decoders to probe streams:
  // hide each AAC stream that fdk-aac-free must not open.
  int refused_streams = 0;
  for (unsigned i = 0; i < format_context->nb_streams; i++) {
    AVCodecParameters *parameters = format_context->streams[i]->codecpar;
    if (parameters->codec_id == AV_CODEC_ID_AAC &&
        !telosnex_ffmpeg_is_decodable_aac(parameters->extradata,
                                          parameters->extradata_size)) {
      parameters->codec_id = AV_CODEC_ID_NONE;
      format_context->streams[i]->discard = AVDISCARD_ALL;
      refused_streams++;
    }
  }
  if (avformat_find_stream_info(format_context, NULL) < 0) {
    return TELOSNEX_FFMPEG_ERROR_NOT_AUDIO;
  }
  int stream_index = av_find_best_stream(format_context, AVMEDIA_TYPE_AUDIO,
                                         -1, -1, NULL, 0);
  if (stream_index < 0) {
    // AVERROR_DECODER_NOT_FOUND: the build has no decoder for the audio.
    return stream_index == AVERROR_DECODER_NOT_FOUND
               ? TELOSNEX_FFMPEG_ERROR_UNSUPPORTED
               : TELOSNEX_FFMPEG_ERROR_NOT_AUDIO;
  }
  if (format_context->streams[stream_index]->codecpar->codec_id ==
          AV_CODEC_ID_NONE &&
      refused_streams > 0) {
    // The best audio stream is AAC that fdk-aac-free cannot decode.
    decoder->codec = TELOSNEX_FFMPEG_AUDIO_CODEC_AAC;
    return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
  }
  for (unsigned i = 0; i < format_context->nb_streams; i++) {
    if ((int)i != stream_index) {
      format_context->streams[i]->discard = AVDISCARD_ALL;
    }
  }
  decoder->stream_index = stream_index;

  AVStream *stream = format_context->streams[stream_index];
  decoder->codec = telosnex_ffmpeg_audio_codec_for(stream->codecpar->codec_id);
  // The container's duration, else the stream's: an estimate for some
  // formats, such as MP3 without a Xing tag.
  int64_t duration_ms = -1;
  if (format_context->duration > 0) {
    duration_ms = av_rescale(format_context->duration, 1000, AV_TIME_BASE);
  } else if (stream->duration > 0) {
    duration_ms = av_rescale_q(stream->duration, stream->time_base,
                               (AVRational){1, 1000});
  }
  if (duration_ms > 0) {
    decoder->duration_ms =
        duration_ms > UINT32_MAX ? UINT32_MAX : (uint32_t)duration_ms;
  }

  const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
  if (codec == NULL) return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
  decoder->codec_context = avcodec_alloc_context3(codec);
  if (decoder->codec_context == NULL) {
    return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  }
  if (avcodec_parameters_to_context(decoder->codec_context,
                                    stream->codecpar) < 0) {
    return TELOSNEX_FFMPEG_ERROR_DECODE;
  }
  decoder->codec_context->pkt_timebase = stream->time_base;
  // fdk-aac-free refuses the configuration of xHE-AAC, and of HE-AAC that
  // signals no AAC-LC core.
  if (avcodec_open2(decoder->codec_context, codec, NULL) < 0) {
    return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
  }

  decoder->packet = av_packet_alloc();
  decoder->frame = av_frame_alloc();
  if (decoder->packet == NULL || decoder->frame == NULL) {
    return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  }
  return TELOSNEX_FFMPEG_OK;
}

// Converts one decoded frame into decoder->pending.
static int32_t telosnex_ffmpeg_audio_decoder_take_frame(
    telosnex_ffmpeg_audio_decoder *decoder) {
  AVFrame *frame = decoder->frame;
  if (decoder->resampler == NULL || frame->sample_rate != decoder->resampler_rate ||
      frame->format != decoder->resampler_format ||
      av_channel_layout_compare(&frame->ch_layout,
                                &decoder->resampler_layout) != 0) {
    if (decoder->resampler != NULL) {
      int32_t status = telosnex_ffmpeg_pcm_append(
          &decoder->pending, decoder->resampler, NULL, decoder->channels);
      if (status != TELOSNEX_FFMPEG_OK) return status;
      swr_free(&decoder->resampler);
    }
    av_channel_layout_uninit(&decoder->resampler_layout);
    if (av_channel_layout_copy(&decoder->resampler_layout, &frame->ch_layout) <
            0 ||
        swr_alloc_set_opts2(&decoder->resampler, &decoder->output_layout,
                            AV_SAMPLE_FMT_S16, (int)decoder->sample_rate,
                            &frame->ch_layout,
                            (enum AVSampleFormat)frame->format,
                            frame->sample_rate, 0, NULL) < 0 ||
        swr_init(decoder->resampler) < 0) {
      return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    }
    decoder->resampler_rate = frame->sample_rate;
    decoder->resampler_format = frame->format;
    if (decoder->frames_decoded == 0) {
      decoder->source_sample_rate = (uint32_t)frame->sample_rate;
      decoder->source_channels = (uint32_t)frame->ch_layout.nb_channels;
    }
  }
  decoder->frames_decoded++;
  return telosnex_ffmpeg_pcm_append(&decoder->pending, decoder->resampler,
                                    frame, decoder->channels);
}

// Decodes into decoder->pending until it holds at least target bytes, its
// limit cuts it (pending.truncated), or the output is complete
// (decoder->finished).
static int32_t telosnex_ffmpeg_audio_decoder_fill(
    telosnex_ffmpeg_audio_decoder *decoder, size_t target) {
  telosnex_ffmpeg_pcm_output *pcm = &decoder->pending;
  while (!decoder->decoded_all) {
    // Frames first: the decoder can hold frames of the last packet.
    for (;;) {
      if (pcm->truncated || pcm->length >= target) return TELOSNEX_FFMPEG_OK;
      int result =
          avcodec_receive_frame(decoder->codec_context, decoder->frame);
      if (result == AVERROR(EAGAIN)) break;
      if (result == AVERROR_EOF) {
        decoder->decoded_all = 1;
        break;
      }
      if (result == AVERROR(ENOMEM)) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      // A corrupt frame. Stop at the first error while draining, so a
      // decoder that keeps failing cannot loop.
      if (result < 0) {
        if (decoder->draining) {
          decoder->decoded_all = 1;
          break;
        }
        continue;
      }
      AVFrame *frame = decoder->frame;
      if (frame->nb_samples <= 0 || frame->sample_rate <= 0 ||
          frame->ch_layout.nb_channels <= 0) {
        av_frame_unref(frame);
        continue;
      }
      int32_t status = telosnex_ffmpeg_audio_decoder_take_frame(decoder);
      av_frame_unref(frame);
      if (status != TELOSNEX_FFMPEG_OK) return status;
    }
    if (decoder->decoded_all) break;
    if (decoder->draining) {
      // EAGAIN while draining: no frame will come.
      decoder->decoded_all = 1;
      break;
    }

    int result = av_read_frame(decoder->format_context, decoder->packet);
    if (result < 0) {
      decoder->draining = 1;
      result = avcodec_send_packet(decoder->codec_context, NULL);
    } else if (decoder->packet->stream_index != decoder->stream_index) {
      av_packet_unref(decoder->packet);
      continue;
    } else {
      result = avcodec_send_packet(decoder->codec_context, decoder->packet);
      av_packet_unref(decoder->packet);
    }
    // Skip a corrupt packet: decoders report it with different errors (the
    // libfdk_aac wrapper with AVERROR_UNKNOWN). EAGAIN cannot happen: the
    // frames are received before every packet.
    if (result == AVERROR(ENOMEM)) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  }
  if (!decoder->finished && !pcm->truncated) {
    if (decoder->resampler != NULL) {
      int32_t status = telosnex_ffmpeg_pcm_append(pcm, decoder->resampler,
                                                  NULL, decoder->channels);
      if (status != TELOSNEX_FFMPEG_OK) return status;
    }
    decoder->finished = 1;
  }
  return TELOSNEX_FFMPEG_OK;
}

// Reads every packet and lists it in decoder->packets.
static int32_t telosnex_ffmpeg_audio_decoder_index(
    telosnex_ffmpeg_audio_decoder *decoder) {
  AVFormatContext *format_context = decoder->format_context;
  AVStream *stream = format_context->streams[decoder->stream_index];
  if (decoder->codec != TELOSNEX_FFMPEG_AUDIO_CODEC_MP3 ||
      strcmp(format_context->iformat->name, "mp3") != 0 ||
      stream->codecpar->sample_rate <= 0) {
    return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
  }
  const uint8_t *input = decoder->memory_input.data;
  const size_t input_length = decoder->memory_input.length;
  decoder->input_rate = (uint32_t)stream->codecpar->sample_rate;
  const AVRational sample_base = {1, (int)decoder->input_rate};
  uint32_t capacity = 0;
  uint32_t start_skip = 0;
  uint64_t end_skip = 0;
  AVPacket *packet = decoder->packet;
  while (av_read_frame(format_context, packet) >= 0) {
    if (packet->stream_index != decoder->stream_index) {
      av_packet_unref(packet);
      continue;
    }
    int64_t samples =
        av_rescale_q(packet->duration, stream->time_base, sample_base);
    if (decoder->packet_samples == 0 && samples > 0 && samples <= 1152) {
      decoder->packet_samples = (uint32_t)samples;
    }
    // Later reads take the packet from the input, so it must be there as is.
    if (samples <= 0 || samples != decoder->packet_samples ||
        packet->pos < 0 || packet->size <= 0 ||
        (uint64_t)packet->pos + (uint64_t)packet->size > input_length ||
        memcmp(input + packet->pos, packet->data, (size_t)packet->size) != 0) {
      av_packet_unref(packet);
      return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
    }
    size_t skip_size = 0;
    const uint8_t *skip = av_packet_get_side_data(
        packet, AV_PKT_DATA_SKIP_SAMPLES, &skip_size);
    if (skip != NULL && skip_size >= 8) {
      if (decoder->packet_count == 0) start_skip = AV_RL32(skip);
      end_skip += AV_RL32(skip + 4);
    }
    if (decoder->packet_count == capacity) {
      capacity = capacity == 0 ? 1024 : capacity * 2;
      telosnex_ffmpeg_packet_entry *grown =
          (telosnex_ffmpeg_packet_entry *)realloc(
              decoder->packets, (size_t)capacity * sizeof(*grown));
      if (grown == NULL) {
        av_packet_unref(packet);
        return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      }
      decoder->packets = grown;
    }
    decoder->packets[decoder->packet_count++] = (telosnex_ffmpeg_packet_entry){
        (uint32_t)packet->pos, (uint32_t)packet->size};
    av_packet_unref(packet);
  }
  const uint64_t raw =
      (uint64_t)decoder->packet_count * decoder->packet_samples;
  if (raw <= start_skip + end_skip) return TELOSNEX_FFMPEG_ERROR_DECODE;
  decoder->raw_start = start_skip;
  decoder->raw_end = (int64_t)(raw - end_skip);
  int64_t frames =
      av_rescale(decoder->raw_end - decoder->raw_start, decoder->sample_rate,
                 decoder->input_rate);
  if (frames <= 0) return TELOSNEX_FFMPEG_ERROR_DECODE;
  if (frames > UINT32_MAX) return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
  decoder->total_frames = (uint32_t)frames;
  decoder->raw_position = decoder->raw_start;
  // The index holds the padding, so the decoder must not cut it.
  decoder->codec_context->flags2 |= AV_CODEC_FLAG2_SKIP_MANUAL;
  return TELOSNEX_FFMPEG_OK;
}

// Gives the resampler silence up to raw sample [end].
static int32_t telosnex_ffmpeg_audio_decoder_fill_silence(
    telosnex_ffmpeg_audio_decoder *decoder, int64_t end) {
  const AVCodecContext *codec_context = decoder->codec_context;
  while (decoder->raw_position < end) {
    int64_t samples = end - decoder->raw_position;
    if (samples > decoder->packet_samples) samples = decoder->packet_samples;
    AVFrame *frame = decoder->frame;
    av_frame_unref(frame);
    frame->nb_samples = (int)samples;
    frame->sample_rate = (int)decoder->input_rate;
    frame->format = decoder->resampler != NULL ? decoder->resampler_format
                                               : codec_context->sample_fmt;
    const AVChannelLayout *layout = decoder->resampler != NULL
                                        ? &decoder->resampler_layout
                                        : &codec_context->ch_layout;
    if (av_channel_layout_copy(&frame->ch_layout, layout) < 0 ||
        av_frame_get_buffer(frame, 0) < 0) {
      av_frame_unref(frame);
      return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    }
    av_samples_set_silence(frame->extended_data, 0, frame->nb_samples,
                           frame->ch_layout.nb_channels,
                           (enum AVSampleFormat)frame->format);
    // Silence is no decoded audio.
    const int frames_decoded = decoder->frames_decoded;
    int32_t status = telosnex_ffmpeg_audio_decoder_take_frame(decoder);
    decoder->frames_decoded = frames_decoded;
    av_frame_unref(frame);
    if (status != TELOSNEX_FFMPEG_OK) return status;
    decoder->raw_position += samples;
  }
  return TELOSNEX_FFMPEG_OK;
}

// Drops the output between the resampler's start and the seek target.
static void telosnex_ffmpeg_audio_decoder_drop(
    telosnex_ffmpeg_audio_decoder *decoder) {
  telosnex_ffmpeg_pcm_output *pcm = &decoder->pending;
  if (decoder->drop_frames == 0 || pcm->length == 0) return;
  const size_t frame_bytes = (size_t)decoder->channels * 2;
  size_t bytes = (size_t)decoder->drop_frames * frame_bytes;
  if (bytes > pcm->length) bytes = pcm->length;
  memmove(pcm->data, pcm->data + bytes, pcm->length - bytes);
  pcm->length -= bytes;
  decoder->drop_frames -= (uint32_t)(bytes / frame_bytes);
}

// telosnex_ffmpeg_audio_decoder_fill for a seekable decoder.
static int32_t telosnex_ffmpeg_audio_decoder_fill_seekable(
    telosnex_ffmpeg_audio_decoder *decoder, size_t target) {
  telosnex_ffmpeg_pcm_output *pcm = &decoder->pending;
  AVCodecContext *codec_context = decoder->codec_context;
  int32_t status = TELOSNEX_FFMPEG_OK;
  while (!decoder->finished && pcm->length < target) {
    if (decoder->raw_position < decoder->raw_end &&
        decoder->next_packet < decoder->packet_count) {
      const uint32_t index = decoder->next_packet++;
      const telosnex_ffmpeg_packet_entry entry = decoder->packets[index];
      if (av_new_packet(decoder->packet, (int)entry.size) < 0) {
        return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      }
      // The decoder reads ahead of a full packet. As in a packet of
      // av_read_frame, the padding holds the input that follows.
      size_t readable = decoder->memory_input.length - entry.offset;
      if (readable > (size_t)entry.size + AV_INPUT_BUFFER_PADDING_SIZE) {
        readable = (size_t)entry.size + AV_INPUT_BUFFER_PADDING_SIZE;
      }
      memcpy(decoder->packet->data, decoder->memory_input.data + entry.offset,
             readable);
      int result = avcodec_send_packet(codec_context, decoder->packet);
      av_packet_unref(decoder->packet);
      if (result == AVERROR(ENOMEM)) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      // An MP3 packet decodes to one frame at once. Without it, the next
      // frame or the end fills the gap with silence.
      if (result < 0) continue;
      AVFrame *frame = decoder->frame;
      result = avcodec_receive_frame(codec_context, frame);
      if (result == AVERROR(ENOMEM)) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      if (result < 0) continue;
      const int64_t first = (int64_t)index * decoder->packet_samples;
      int64_t end = first + decoder->packet_samples;
      if (end > decoder->raw_end) end = decoder->raw_end;
      if (frame->nb_samples != (int)decoder->packet_samples ||
          frame->sample_rate != (int)decoder->input_rate ||
          end <= decoder->raw_position) {
        // Another format, or a packet before the target.
        av_frame_unref(frame);
        continue;
      }
      if (first > decoder->raw_position) {
        AVFrame *decoded = av_frame_alloc();
        if (decoded == NULL) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
        av_frame_move_ref(decoded, frame);
        status = telosnex_ffmpeg_audio_decoder_fill_silence(decoder, first);
        av_frame_unref(frame);
        av_frame_move_ref(frame, decoded);
        av_frame_free(&decoded);
        if (status != TELOSNEX_FFMPEG_OK) return status;
      }
      const int64_t cut = decoder->raw_position - first;
      const int planar = av_sample_fmt_is_planar(frame->format);
      const int planes = planar ? frame->ch_layout.nb_channels : 1;
      const int step = av_get_bytes_per_sample(frame->format) *
                       (planar ? 1 : frame->ch_layout.nb_channels);
      // MP3 has at most 2 channels, so extended_data is data.
      for (int plane = 0; plane < planes; plane++) {
        frame->data[plane] += cut * step;
      }
      frame->nb_samples = (int)(end - decoder->raw_position);
      status = telosnex_ffmpeg_audio_decoder_take_frame(decoder);
      av_frame_unref(frame);
      if (status != TELOSNEX_FFMPEG_OK) return status;
      decoder->raw_position = end;
    } else {
      status = telosnex_ffmpeg_audio_decoder_fill_silence(decoder,
                                                          decoder->raw_end);
      if (status == TELOSNEX_FFMPEG_OK && decoder->resampler != NULL) {
        status = telosnex_ffmpeg_pcm_append(pcm, decoder->resampler, NULL,
                                            decoder->channels);
      }
      if (status != TELOSNEX_FFMPEG_OK) return status;
      decoder->finished = 1;
    }
    telosnex_ffmpeg_audio_decoder_drop(decoder);
  }
  if (decoder->finished) {
    // The resampler can round the length differently.
    const size_t rest = (size_t)(decoder->total_frames - decoder->position) *
                        decoder->channels * 2;
    if (pcm->length < rest) {
      const size_t missing = rest - pcm->length;
      if (telosnex_ffmpeg_pcm_reserve(pcm, missing) != (int64_t)missing) {
        return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
      }
      memset(pcm->data + pcm->length, 0, missing);
    }
    pcm->length = rest;
  }
  return TELOSNEX_FFMPEG_OK;
}

#endif

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_decode_audio_pcm16(
    const uint8_t *input,
    uint32_t input_length,
    uint32_t sample_rate,
    uint32_t channels,
    uint32_t max_seconds,
    telosnex_ffmpeg_audio *output) {
  if (output == NULL) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  memset(output, 0, sizeof(*output));
  if (input == NULL || input_length == 0 || sample_rate < 8000 ||
      sample_rate > 192000 || (channels != 1 && channels != 2)) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }

#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_audio_decoder decoder;
  memset(&decoder, 0, sizeof(decoder));
  int32_t status = telosnex_ffmpeg_audio_decoder_start(
      &decoder, input, input_length, sample_rate, channels);
  if (status == TELOSNEX_FFMPEG_OK) {
    if (max_seconds != 0) {
      uint64_t bytes =
          (uint64_t)max_seconds * sample_rate * ((size_t)channels * 2);
      if (bytes < decoder.pending.limit) decoder.pending.limit = (size_t)bytes;
    }
    status = telosnex_ffmpeg_audio_decoder_fill(&decoder, SIZE_MAX);
  }
  if (status == TELOSNEX_FFMPEG_OK && decoder.frames_decoded == 0) {
    status = TELOSNEX_FFMPEG_ERROR_DECODE;
  }
  if (status == TELOSNEX_FFMPEG_OK) {
    output->data = decoder.pending.data;
    output->length = (uint32_t)decoder.pending.length;
    output->sample_rate = sample_rate;
    output->channels = channels;
    output->source_sample_rate = decoder.source_sample_rate;
    output->source_channels = decoder.source_channels;
    output->truncated = (uint32_t)decoder.pending.truncated;
    decoder.pending.data = NULL;
  }
  output->codec = decoder.codec;
  telosnex_ffmpeg_audio_decoder_close(&decoder);
  return status;
#else
  (void)max_seconds;
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

static int32_t telosnex_ffmpeg_open_audio(
    const char *path,
    const uint8_t *input,
    uint32_t input_length,
    uint32_t sample_rate,
    uint32_t channels,
    telosnex_ffmpeg_audio_decoder **decoder,
    telosnex_ffmpeg_audio_stream_info *info) {
  if (decoder == NULL || info == NULL) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  *decoder = NULL;
  memset(info, 0, sizeof(*info));
  if ((!path && (input == NULL || input_length == 0)) || sample_rate < 8000 ||
      sample_rate > 192000 || (channels != 1 && channels != 2)) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_audio_decoder *opened =
      (telosnex_ffmpeg_audio_decoder *)calloc(1, sizeof(*opened));
  if (opened == NULL) return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  if (path != NULL) {
#if defined(TELOSNEX_FFMPEG_FILE_INPUT)
    int32_t status = telosnex_ffmpeg_open_file(&opened->file, path);
    if (status != TELOSNEX_FFMPEG_OK) {
      free(opened);
      return status;
    }
    opened->has_file = 1;
#else
    free(opened);
    return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED;
#endif
  }
  int32_t status = telosnex_ffmpeg_audio_decoder_start(
      opened, input, input_length, sample_rate, channels);
#if defined(TELOSNEX_FFMPEG_FILE_INPUT)
  if (opened->file.failed) status = TELOSNEX_FFMPEG_ERROR_FILE_IO;
#endif
  info->codec = opened->codec;
  if (status != TELOSNEX_FFMPEG_OK) {
    telosnex_ffmpeg_audio_decoder_release(opened);
    return status;
  }
  info->duration_ms = opened->duration_ms;
  *decoder = opened;
  return TELOSNEX_FFMPEG_OK;
#else
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_audio_decoder_open(
    const uint8_t *input,
    uint32_t input_length,
    uint32_t sample_rate,
    uint32_t channels,
    telosnex_ffmpeg_audio_decoder **decoder,
    telosnex_ffmpeg_audio_stream_info *info) {
  return telosnex_ffmpeg_open_audio(NULL, input, input_length, sample_rate,
                                   channels, decoder, info);
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_audio_decoder_open_file(
    const char *path,
    uint32_t sample_rate,
    uint32_t channels,
    telosnex_ffmpeg_audio_decoder **decoder,
    telosnex_ffmpeg_audio_stream_info *info) {
  return telosnex_ffmpeg_open_audio(path, NULL, 0, sample_rate, channels,
                                   decoder, info);
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_audio_decoder_open_seekable(
    const uint8_t *input,
    uint32_t input_length,
    uint32_t sample_rate,
    uint32_t channels,
    telosnex_ffmpeg_audio_decoder **decoder,
    telosnex_ffmpeg_seekable_info *info) {
  if (decoder == NULL || info == NULL) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  memset(info, 0, sizeof(*info));
  telosnex_ffmpeg_audio_stream_info stream_info;
  // The output format can depend on the source: set it after the open.
  int32_t status = telosnex_ffmpeg_open_audio(
      NULL, input, input_length, sample_rate == 0 ? 48000 : sample_rate,
      channels == 0 ? 2 : channels, decoder, &stream_info);
  info->codec = stream_info.codec;
  if (status != TELOSNEX_FFMPEG_OK) return status;
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_audio_decoder *opened = *decoder;
  const AVCodecParameters *source =
      opened->format_context->streams[opened->stream_index]->codecpar;
  if (sample_rate == 0) opened->sample_rate = (uint32_t)source->sample_rate;
  if (channels == 0 && source->ch_layout.nb_channels == 1) {
    opened->channels = 1;
    av_channel_layout_uninit(&opened->output_layout);
    av_channel_layout_default(&opened->output_layout, 1);
  }
  status = telosnex_ffmpeg_audio_decoder_index(opened);
  if (status != TELOSNEX_FFMPEG_OK) {
    telosnex_ffmpeg_audio_decoder_release(opened);
    *decoder = NULL;
    return status;
  }
  info->sample_rate = opened->sample_rate;
  info->channels = opened->channels;
  info->frames = opened->total_frames;
#endif
  return TELOSNEX_FFMPEG_OK;
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_audio_decoder_seek(
    telosnex_ffmpeg_audio_decoder *decoder,
    uint32_t frame) {
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  if (decoder == NULL || decoder->failed || decoder->packets == NULL ||
      frame > decoder->total_frames) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
  if (frame == decoder->position) return TELOSNEX_FFMPEG_OK;
  const int64_t divisor =
      av_gcd(decoder->input_rate, decoder->sample_rate);
  const int64_t input_step = decoder->input_rate / divisor;
  const int64_t output_step = decoder->sample_rate / divisor;
  int64_t source = (int64_t)frame * input_step / output_step;
  if (input_step != output_step) {
    // Give the resampler earlier audio for its filter, from a sample that
    // falls exactly on an output frame.
    source = source > 1024 ? source - 1024 : 0;
    source -= source % input_step;
  }
  decoder->drop_frames =
      (uint32_t)(frame - source / input_step * output_step);
  if (input_step == output_step) decoder->drop_frames = 0;
  decoder->raw_position = decoder->raw_start + source;
  decoder->position = frame;
  decoder->finished = 0;
  decoder->pending.length = 0;
  decoder->pending.truncated = 0;
  swr_free(&decoder->resampler);
  avcodec_flush_buffers(decoder->codec_context);

  // An MP3 frame uses up to 511 bytes of the frames before it, and their
  // filter state. 38 bytes of a frame can be its header and side information.
  uint32_t packet =
      (uint32_t)(decoder->raw_position / decoder->packet_samples);
  if (packet > decoder->packet_count) packet = decoder->packet_count;
  const uint32_t limit = packet > 128 ? packet - 128 : 0;
  packet = packet > 2 ? packet - 2 : 0;
  uint32_t reservoir = 0;
  while (packet > limit && reservoir < 511) {
    packet--;
    const uint32_t size = decoder->packets[packet].size;
    if (size > 38) reservoir += size - 38;
  }
  decoder->next_packet = packet;
  return TELOSNEX_FFMPEG_OK;
#else
  (void)decoder;
  (void)frame;
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_audio_decoder_read(
    telosnex_ffmpeg_audio_decoder *decoder,
    uint32_t max_frames,
    telosnex_ffmpeg_audio *output) {
  if (output == NULL) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  memset(output, 0, sizeof(*output));
  if (decoder == NULL || decoder->failed || max_frames == 0 ||
      (uint64_t)max_frames * decoder->channels * 2 > UINT32_MAX) {
    return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  }
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  const size_t frame_bytes = (size_t)decoder->channels * 2;
  const size_t wanted = (size_t)max_frames * frame_bytes;
  telosnex_ffmpeg_pcm_output *pcm = &decoder->pending;
  int32_t status = TELOSNEX_FFMPEG_OK;
  // Room for the piece first, so the buffer does not grow by doubling.
  if (pcm->length < wanted && !decoder->finished &&
      telosnex_ffmpeg_pcm_reserve(pcm, wanted - pcm->length) < 0) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  }
  if (status == TELOSNEX_FFMPEG_OK) {
    status = decoder->packets != NULL
                 ? telosnex_ffmpeg_audio_decoder_fill_seekable(decoder, wanted)
                 : telosnex_ffmpeg_audio_decoder_fill(decoder, wanted);
#if defined(TELOSNEX_FFMPEG_FILE_INPUT)
    if (decoder->file.failed) status = TELOSNEX_FFMPEG_ERROR_FILE_IO;
#endif
  }
  if (status == TELOSNEX_FFMPEG_OK && decoder->finished &&
      decoder->frames_decoded == 0 && decoder->packets == NULL) {
    status = TELOSNEX_FFMPEG_ERROR_DECODE;
  }
  // The pending output is at most 4 GiB; a read that reaches the limit
  // without its piece cannot go on.
  if (status == TELOSNEX_FFMPEG_OK && pcm->truncated && pcm->length < wanted) {
    status = TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
  }
  if (status != TELOSNEX_FFMPEG_OK) {
    decoder->failed = 1;
    return status;
  }

  size_t length = pcm->length < wanted ? pcm->length : wanted;
  size_t rest = pcm->length - length;
  uint8_t *rest_data = NULL;
  if (rest > 0) {
    rest_data = (uint8_t *)malloc(rest);
    if (rest_data == NULL) {
      decoder->failed = 1;
      return TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY;
    }
    memcpy(rest_data, pcm->data + length, rest);
  }
  if (length > 0) {
    output->data = pcm->data;
  } else {
    free(pcm->data);
  }
  pcm->data = rest_data;
  pcm->length = rest;
  pcm->capacity = rest;
  pcm->truncated = 0;
  decoder->position += (uint32_t)(length / frame_bytes);
  output->length = (uint32_t)length;
  output->sample_rate = decoder->sample_rate;
  output->channels = decoder->channels;
  output->codec = decoder->codec;
  output->source_sample_rate = decoder->source_sample_rate;
  output->source_channels = decoder->source_channels;
  return TELOSNEX_FFMPEG_OK;
#else
  return TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED;
#endif
}

TELOSNEX_FFMPEG_EXPORT void telosnex_ffmpeg_audio_decoder_release(
    telosnex_ffmpeg_audio_decoder *decoder) {
  if (decoder == NULL) return;
#if defined(TELOSNEX_FFMPEG_WITH_FFMPEG)
  telosnex_ffmpeg_audio_decoder_close(decoder);
#endif
  free(decoder);
}

TELOSNEX_FFMPEG_EXPORT void telosnex_ffmpeg_image_release(telosnex_ffmpeg_image *image) {
  if (image == NULL) return;
  free(image->data);
  memset(image, 0, sizeof(*image));
}

TELOSNEX_FFMPEG_EXPORT void telosnex_ffmpeg_buffer_release(
    telosnex_ffmpeg_buffer *buffer) {
  if (buffer == NULL) return;
  free(buffer->data);
  memset(buffer, 0, sizeof(*buffer));
}

TELOSNEX_FFMPEG_EXPORT void telosnex_ffmpeg_encoded_image_release(
    telosnex_ffmpeg_encoded_image *image) {
  if (image == NULL) return;
  free(image->data);
  memset(image, 0, sizeof(*image));
}

TELOSNEX_FFMPEG_EXPORT void telosnex_ffmpeg_audio_release(
    telosnex_ffmpeg_audio *audio) {
  if (audio == NULL) return;
  free(audio->data);
  memset(audio, 0, sizeof(*audio));
}

TELOSNEX_FFMPEG_EXPORT const char *telosnex_ffmpeg_error_message(int32_t status) {
  switch (status) {
    case TELOSNEX_FFMPEG_OK:
      return "success";
    case TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT:
      return "invalid argument";
    case TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED:
      return "FFmpeg is not linked into this build";
    case TELOSNEX_FFMPEG_ERROR_DECODE:
      return "recognized image or audio data could not be decoded";
    case TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY:
      return "out of memory";
    case TELOSNEX_FFMPEG_ERROR_UNSUPPORTED:
      return "format, codec or dimensions are unsupported by this build";
    case TELOSNEX_FFMPEG_ERROR_NOT_IMAGE:
      return "input is not a recognized image";
    case TELOSNEX_FFMPEG_ERROR_ENCODE:
      return "RGBA pixels could not be encoded";
    case TELOSNEX_FFMPEG_ERROR_NOT_AUDIO:
      return "input is not recognized audio";
    case TELOSNEX_FFMPEG_ERROR_FILE_IO:
      return "could not open or read the audio file";
    default:
      return "unknown telosnex_ffmpeg error";
  }
}
