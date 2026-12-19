// Raw packets for Live. The file decoder in telosnex_ffmpeg.c still uses
// FFmpeg's own Opus decoder and demuxers.
#include "telosnex_ffmpeg.h"
#include <opus.h>
#include <stdlib.h>

struct telosnex_ffmpeg_opus {
  OpusEncoder *encoder;
  OpusDecoder *decoder;
};

void telosnex_ffmpeg_opus_release(void *handle) {
  telosnex_ffmpeg_opus *s = handle;
  if (!s) return;
  if (s->encoder) opus_encoder_destroy(s->encoder);
  if (s->decoder) opus_decoder_destroy(s->decoder);
  free(s);
}

telosnex_ffmpeg_opus *telosnex_ffmpeg_opus_open(int32_t encode) {
  telosnex_ffmpeg_opus *s = calloc(1, sizeof(*s));
  if (!s) return NULL;
  int err;
  if (encode) {
    s->encoder = opus_encoder_create(24000, 1, OPUS_APPLICATION_VOIP, &err);
    if (s->encoder && opus_encoder_ctl(s->encoder, OPUS_SET_BITRATE(32000)) == OPUS_OK &&
        opus_encoder_ctl(s->encoder, OPUS_SET_COMPLEXITY(5)) == OPUS_OK) return s;
  } else {
    s->decoder = opus_decoder_create(24000, 1, &err);
    if (s->decoder) return s;
  }
  telosnex_ffmpeg_opus_release(s);
  return NULL;
}

int32_t telosnex_ffmpeg_opus_process(telosnex_ffmpeg_opus *s,
    const uint8_t *input, uint32_t size, uint8_t *output, uint32_t capacity) {
  if (!s || !output || (size && !input)) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  if (s->encoder) {
    if (size != 960 || capacity < 1275) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
    int n = opus_encode(s->encoder, (const opus_int16 *)input, 480, output, 1275);
    return n > 0 ? n : TELOSNEX_FFMPEG_ERROR_ENCODE;
  }
  if (size > 1500 || capacity < 5760) return TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT;
  // A lost packet requests exactly 20 ms of packet loss concealment. A
  // received packet can carry up to 120 ms, even from a stereo peer.
  int n = opus_decode(s->decoder, size ? input : NULL, size,
                      (opus_int16 *)output, size ? 2880 : 480, 0);
  return n > 0 ? n * 2 : TELOSNEX_FFMPEG_ERROR_DECODE;
}
