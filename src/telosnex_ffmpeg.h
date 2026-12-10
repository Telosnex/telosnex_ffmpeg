#ifndef TELOSNEX_FFMPEG_H_
#define TELOSNEX_FFMPEG_H_

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define TELOSNEX_FFMPEG_EXPORT __declspec(dllexport)
#else
#define TELOSNEX_FFMPEG_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Increment only when the C ABI changes incompatibly. Dart rejects a native or
// Wasm module with a different version before making any other calls.
#define TELOSNEX_FFMPEG_ABI_VERSION 5u

typedef enum telosnex_ffmpeg_status {
  TELOSNEX_FFMPEG_OK = 0,
  TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT = -1,
  TELOSNEX_FFMPEG_ERROR_FFMPEG_NOT_LINKED = -2,
  TELOSNEX_FFMPEG_ERROR_DECODE = -3,
  TELOSNEX_FFMPEG_ERROR_OUT_OF_MEMORY = -4,
  TELOSNEX_FFMPEG_ERROR_UNSUPPORTED = -5,
  TELOSNEX_FFMPEG_ERROR_NOT_IMAGE = -6,
  TELOSNEX_FFMPEG_ERROR_ENCODE = -7,
  TELOSNEX_FFMPEG_ERROR_NOT_AUDIO = -8
} telosnex_ffmpeg_status;

typedef enum telosnex_ffmpeg_pixel_format {
  TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888 = 1
} telosnex_ffmpeg_pixel_format;

typedef enum telosnex_ffmpeg_box_alpha_mode {
  // Average all four channels from every source pixel.
  TELOSNEX_FFMPEG_BOX_ALPHA_INCLUDE = 0,
  // Ignore every source pixel whose alpha is not exactly 255. Retained cells
  // are opaque; cells without an opaque sample remain transparent black.
  TELOSNEX_FFMPEG_BOX_ALPHA_OPAQUE_ONLY = 1
} telosnex_ffmpeg_box_alpha_mode;

typedef enum telosnex_ffmpeg_image_format {
  TELOSNEX_FFMPEG_IMAGE_FORMAT_UNKNOWN = 0,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_JPEG = 1,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_PNG = 2,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_APNG = 3,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_WEBP = 4,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_GIF = 5,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_BMP = 6,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_TIFF = 7,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_AVIF = 8,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_PSD = 9,
  TELOSNEX_FFMPEG_IMAGE_FORMAT_ICO = 10
} telosnex_ffmpeg_image_format;

// Values intentionally match EXIF Orientation tag values.
typedef enum telosnex_ffmpeg_orientation {
  TELOSNEX_FFMPEG_ORIENTATION_NORMAL = 1,
  TELOSNEX_FFMPEG_ORIENTATION_FLIP_HORIZONTAL = 2,
  TELOSNEX_FFMPEG_ORIENTATION_ROTATE_180 = 3,
  TELOSNEX_FFMPEG_ORIENTATION_FLIP_VERTICAL = 4,
  TELOSNEX_FFMPEG_ORIENTATION_TRANSPOSE = 5,
  TELOSNEX_FFMPEG_ORIENTATION_ROTATE_90 = 6,
  TELOSNEX_FFMPEG_ORIENTATION_TRANSVERSE = 7,
  TELOSNEX_FFMPEG_ORIENTATION_ROTATE_270 = 8
} telosnex_ffmpeg_orientation;

// Resampling filter of telosnex_ffmpeg_scale_rgba.
typedef enum telosnex_ffmpeg_scale_filter {
  // Averages the source pixels each output pixel covers. Good for large
  // reductions; softer than Lanczos.
  TELOSNEX_FFMPEG_SCALE_FILTER_AREA = 0,
  TELOSNEX_FFMPEG_SCALE_FILTER_BILINEAR = 1,
  TELOSNEX_FFMPEG_SCALE_FILTER_BICUBIC = 2,
  // Sharpest. May ring slightly at hard edges.
  TELOSNEX_FFMPEG_SCALE_FILTER_LANCZOS = 3
} telosnex_ffmpeg_scale_filter;

// Codec of the audio stream that telosnex_ffmpeg_decode_audio_pcm16 decoded.
typedef enum telosnex_ffmpeg_audio_codec {
  TELOSNEX_FFMPEG_AUDIO_CODEC_UNKNOWN = 0,
  TELOSNEX_FFMPEG_AUDIO_CODEC_AAC = 1,
  TELOSNEX_FFMPEG_AUDIO_CODEC_MP3 = 2,
  TELOSNEX_FFMPEG_AUDIO_CODEC_OPUS = 3,
  TELOSNEX_FFMPEG_AUDIO_CODEC_VORBIS = 4,
  TELOSNEX_FFMPEG_AUDIO_CODEC_FLAC = 5,
  TELOSNEX_FFMPEG_AUDIO_CODEC_ALAC = 6,
  TELOSNEX_FFMPEG_AUDIO_CODEC_PCM = 7
} telosnex_ffmpeg_audio_codec;

typedef enum telosnex_ffmpeg_jpeg_chroma {
  TELOSNEX_FFMPEG_JPEG_CHROMA_420 = 0,
  TELOSNEX_FFMPEG_JPEG_CHROMA_444 = 1
} telosnex_ffmpeg_jpeg_chroma;

// Owned output from telosnex_ffmpeg_decode_image_rgba. Keep upstream AVFrame and
// AVCodecContext details out of this ABI: this exact struct is shared by FFI
// and Wasm, and remains stable when FFmpeg changes.
typedef struct telosnex_ffmpeg_image {
  uint8_t *data;
  uint32_t length;
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t pixel_format;
} telosnex_ffmpeg_image;

// Owned encoded bytes returned by an encoder operation.
typedef struct telosnex_ffmpeg_buffer {
  uint8_t *data;
  uint32_t length;
} telosnex_ffmpeg_buffer;

// Probe information without decoded pixels. has_alpha is -1 when the container
// cannot answer without decoding, 0 for no, and 1 for yes. frame_count is zero
// when the container does not advertise a count.
typedef struct telosnex_ffmpeg_image_info {
  uint32_t format;
  uint32_t width;
  uint32_t height;
  uint32_t display_width;
  uint32_t display_height;
  uint32_t orientation;
  uint32_t frame_count;
  int32_t has_alpha;
} telosnex_ffmpeg_image_info;

typedef struct telosnex_ffmpeg_transcode_options {
  uint32_t output_format;
  uint32_t max_width;
  uint32_t max_height;
  uint32_t apply_orientation;
  uint32_t crop_x;
  uint32_t crop_y;
  uint32_t crop_width;
  uint32_t crop_height;
  uint32_t fill_x;
  uint32_t fill_y;
  uint32_t fill_width;
  uint32_t fill_height;
  uint32_t fill_argb;
  uint32_t jpeg_quality;
  uint32_t jpeg_chroma;
  uint32_t jpeg_background_argb;
  uint32_t png_compression_level;
  uint32_t passthrough_if_unchanged;
} telosnex_ffmpeg_transcode_options;

// Owned output of telosnex_ffmpeg_decode_audio_pcm16: interleaved signed
// 16-bit little-endian PCM. source_sample_rate and source_channels are what
// the decoder produced, before conversion. For HE-AAC that is the AAC-LC
// core: half the rate of the stream, and mono for HE-AAC v2.
typedef struct telosnex_ffmpeg_audio {
  uint8_t *data;
  uint32_t length;
  uint32_t sample_rate;
  uint32_t channels;
  uint32_t codec;
  uint32_t source_sample_rate;
  uint32_t source_channels;
  uint32_t truncated;
} telosnex_ffmpeg_audio;

typedef struct telosnex_ffmpeg_encoded_image {
  uint8_t *data;
  uint32_t length;
  uint32_t width;
  uint32_t height;
  uint32_t format;
} telosnex_ffmpeg_encoded_image;

TELOSNEX_FFMPEG_EXPORT uint32_t telosnex_ffmpeg_abi_version(void);
TELOSNEX_FFMPEG_EXPORT const char *telosnex_ffmpeg_build_info(void);
TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_has_ffmpeg(void);

// Reads image format, geometry, EXIF orientation, frame count, and alpha hints
// without decoding a pixel buffer.
TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_probe_image(
    const uint8_t *input,
    uint32_t input_length,
    telosnex_ffmpeg_image_info *output);

// Probes arbitrary encoded bytes as an image, decodes the first frame, and
// returns tightly packed RGBA8888. A zero maximum preserves that axis. If both
// maxima are non-zero, aspect ratio is preserved and the image fits within the
// requested box without upscaling.
//
// This coarse operation is intentional: one boundary crossing owns probing,
// decode, scale, pixel conversion, and allocation on native and WebAssembly.
TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_decode_image_rgba(
    const uint8_t *input,
    uint32_t input_length,
    uint32_t max_width,
    uint32_t max_height,
    telosnex_ffmpeg_image *output);

// Decodes the first frame at full resolution and folds completed RGBA rows
// immediately into integer-only destination cells. POSIX native targets
// discard completed scratch pages, avoiding a resident full-resolution RGBA
// intermediate while preserving byte-identical full-frame color conversion.
// Only the small deterministic result crosses the language boundary. The result
// is never upscaled and max_dimension must be nonzero.
TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_decode_image_rgba_box_average(
    const uint8_t *input,
    uint32_t input_length,
    uint32_t max_dimension,
    uint32_t alpha_mode,
    telosnex_ffmpeg_image *output);

// Encodes RGBA8888 as JPEG. Quality is 1..100. background_argb is 0xAARRGGBB
// (the alpha byte is ignored); chroma is TELOSNEX_FFMPEG_JPEG_CHROMA_420 or _444.
TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_encode_jpeg_rgba(
    const uint8_t *rgba,
    uint32_t rgba_length,
    uint32_t width,
    uint32_t height,
    uint32_t stride,
    uint32_t quality,
    uint32_t chroma,
    uint32_t background_argb,
    telosnex_ffmpeg_buffer *output);

// Encodes RGBA8888 pixels as a complete PNG image, preserving alpha.
// Compression level is 0 (fastest) to 9 (smallest).
TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_encode_png_rgba(
    const uint8_t *rgba,
    uint32_t rgba_length,
    uint32_t width,
    uint32_t height,
    uint32_t stride,
    uint32_t compression_level,
    telosnex_ffmpeg_buffer *output);

// Fused first-frame decode, optional EXIF orientation, solid fill, crop,
// fit-within resize, and JPEG/PNG encode. Fill and crop coordinates are in
// oriented coordinates when apply_orientation is nonzero. Zero fill or crop
// width and height disable that operation.
TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_transcode_image(
    const uint8_t *input,
    uint32_t input_length,
    const telosnex_ffmpeg_transcode_options *options,
    telosnex_ffmpeg_encoded_image *output);

// Crops RGBA8888 pixels, then scales the crop to exactly output_width x
// output_height with the filter, an telosnex_ffmpeg_scale_filter. A zero crop
// width and height use the whole image. The output may be larger or smaller
// than the crop, and its aspect ratio may differ. Alpha is not premultiplied:
// the colors of transparent pixels can bleed into their neighbors.
TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_scale_rgba(
    const uint8_t *rgba,
    uint32_t rgba_length,
    uint32_t width,
    uint32_t height,
    uint32_t stride,
    uint32_t crop_x,
    uint32_t crop_y,
    uint32_t crop_width,
    uint32_t crop_height,
    uint32_t output_width,
    uint32_t output_height,
    uint32_t filter,
    telosnex_ffmpeg_image *output);

// Decodes the first audio stream of a file in memory and converts it to
// interleaved signed 16-bit little-endian PCM at sample_rate (8000 to 192000)
// with channels (1 or 2). Decodes MP3, Opus, Vorbis, FLAC, ALAC, PCM and
// AAC-LC in MP4/M4A, MP3, Ogg, Matroska/WebM, WAV, W64, FLAC, ADTS, AIFF and
// CAF. HE-AAC and HE-AAC v2 decode as their AAC-LC core. xHE-AAC and HE-AAC
// without an AAC-LC core return TELOSNEX_FFMPEG_ERROR_UNSUPPORTED.
//
// A nonzero max_seconds stops after that much output and sets truncated.
// Output is also limited to 4 GiB. Corrupt packets are skipped; the call
// fails only if no audio decodes.
TELOSNEX_FFMPEG_EXPORT int32_t telosnex_ffmpeg_decode_audio_pcm16(
    const uint8_t *input,
    uint32_t input_length,
    uint32_t sample_rate,
    uint32_t channels,
    uint32_t max_seconds,
    telosnex_ffmpeg_audio *output);

// Releases output->data and zeroes the struct. Safe on a zeroed image.
TELOSNEX_FFMPEG_EXPORT void telosnex_ffmpeg_image_release(telosnex_ffmpeg_image *image);
TELOSNEX_FFMPEG_EXPORT void telosnex_ffmpeg_buffer_release(telosnex_ffmpeg_buffer *buffer);
TELOSNEX_FFMPEG_EXPORT void telosnex_ffmpeg_encoded_image_release(
    telosnex_ffmpeg_encoded_image *image);
TELOSNEX_FFMPEG_EXPORT void telosnex_ffmpeg_audio_release(
    telosnex_ffmpeg_audio *audio);

TELOSNEX_FFMPEG_EXPORT const char *telosnex_ffmpeg_error_message(int32_t status);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // TELOSNEX_FFMPEG_H_
