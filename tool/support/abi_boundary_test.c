#include "telosnex_ffmpeg.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "abi_boundary_aac_tone.h"

#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,      \
              #condition);                                                     \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static uint32_t fuzz_next(uint32_t *state) {
  *state ^= *state << 13;
  *state ^= *state >> 17;
  *state ^= *state << 5;
  return *state;
}

static int known_malformed_status(int32_t status) {
  return status == TELOSNEX_FFMPEG_OK || status == TELOSNEX_FFMPEG_ERROR_DECODE ||
         status == TELOSNEX_FFMPEG_ERROR_UNSUPPORTED ||
         status == TELOSNEX_FFMPEG_ERROR_NOT_IMAGE;
}

static int known_audio_status(int32_t status) {
  return status == TELOSNEX_FFMPEG_OK || status == TELOSNEX_FFMPEG_ERROR_DECODE ||
         status == TELOSNEX_FFMPEG_ERROR_UNSUPPORTED ||
         status == TELOSNEX_FFMPEG_ERROR_NOT_AUDIO;
}

// A failed decode leaves only the codec, which may name the refused stream.
static void check_audio_empty(const telosnex_ffmpeg_audio *audio) {
  CHECK(audio->data == NULL && audio->length == 0 && audio->sample_rate == 0 &&
        audio->channels == 0 && audio->source_sample_rate == 0 &&
        audio->source_channels == 0 && audio->truncated == 0);
}

// [seconds] of a 16-bit mono WAV at 11025 Hz: a square wave.
static uint8_t *make_wav(uint32_t seconds, uint32_t *length) {
  const uint32_t rate = 11025, samples = rate * seconds, data = samples * 2;
  *length = 44 + data;
  uint8_t *wav = (uint8_t *)calloc(1, *length);
  CHECK(wav != NULL);
  const uint32_t fields[] = {36 + data, 16, 1 | (1u << 16), rate, rate * 2,
                             2 | (16u << 16), data};
  memcpy(wav, "RIFF", 4);
  memcpy(wav + 8, "WAVEfmt ", 8);
  memcpy(wav + 36, "data", 4);
  const uint32_t offsets[] = {4, 16, 20, 24, 28, 32, 40};
  for (int i = 0; i < 7; i++) {
    for (int b = 0; b < 4; b++) {
      wav[offsets[i] + b] = (uint8_t)(fields[i] >> (8 * b));
    }
  }
  for (uint32_t i = 0; i < samples; i++) {
    const int16_t value = (i / 25) % 2 ? 8000 : -8000;
    wav[44 + i * 2] = (uint8_t)value;
    wav[45 + i * 2] = (uint8_t)((uint16_t)value >> 8);
  }
  return wav;
}

// The pieces of telosnex_ffmpeg_audio_decoder_read are the output of
// telosnex_ffmpeg_decode_audio_pcm16: the same bytes, or a failure for both.
static void check_audio_pieces(const uint8_t *input, uint32_t length,
                               uint32_t rate, uint32_t channels,
                               uint32_t max_frames) {
  telosnex_ffmpeg_audio whole = {0};
  const int32_t whole_status =
      telosnex_ffmpeg_decode_audio_pcm16(input, length, rate, channels, 0, &whole);
  telosnex_ffmpeg_audio_decoder *decoder = (telosnex_ffmpeg_audio_decoder *)&whole;
  telosnex_ffmpeg_audio_stream_info info;
  memset(&info, 0xa5, sizeof(info));
  int32_t status = telosnex_ffmpeg_audio_decoder_open(input, length, rate,
                                                      channels, &decoder, &info);
  CHECK(known_audio_status(status));
  CHECK((status == TELOSNEX_FFMPEG_OK) == (decoder != NULL));
  CHECK(info.codec == whole.codec);
  uint8_t *joined = NULL;
  size_t joined_length = 0;
  while (status == TELOSNEX_FFMPEG_OK) {
    telosnex_ffmpeg_audio piece;
    memset(&piece, 0xa5, sizeof(piece));
    status = telosnex_ffmpeg_audio_decoder_read(decoder, max_frames, &piece);
    CHECK(known_audio_status(status));
    if (status != TELOSNEX_FFMPEG_OK) {
      check_audio_empty(&piece);
      // After a failure the decoder takes only release.
      CHECK(telosnex_ffmpeg_audio_decoder_read(decoder, max_frames, &piece) ==
            TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
      break;
    }
    CHECK(piece.length <= max_frames * channels * 2u &&
          piece.length % (channels * 2u) == 0 && piece.truncated == 0 &&
          piece.sample_rate == rate && piece.channels == channels);
    if (piece.length == 0) {
      CHECK(piece.data == NULL);
      // The end stays the end.
      CHECK(telosnex_ffmpeg_audio_decoder_read(decoder, max_frames, &piece) ==
                TELOSNEX_FFMPEG_OK &&
            piece.length == 0);
      break;
    }
    uint8_t *grown = (uint8_t *)realloc(joined, joined_length + piece.length);
    CHECK(grown != NULL);
    joined = grown;
    memcpy(joined + joined_length, piece.data, piece.length);
    joined_length += piece.length;
    telosnex_ffmpeg_audio_release(&piece);
  }
  CHECK((whole_status == TELOSNEX_FFMPEG_OK) == (status == TELOSNEX_FFMPEG_OK));
  if (whole_status == TELOSNEX_FFMPEG_OK && status == TELOSNEX_FFMPEG_OK) {
    CHECK(joined_length == whole.length &&
          memcmp(joined, whole.data, joined_length) == 0);
  }
  telosnex_ffmpeg_audio_decoder_release(decoder);
  telosnex_ffmpeg_audio_release(&whole);
  free(joined);
}

// A seekable decoder reads the same samples after a seek as from the start.
// In a corrupt file (exact = 0) they can differ near the damage: a decode from
// the start brings other state to it. The length is still exact.
static void check_seekable(const uint8_t *input, uint32_t length,
                           uint32_t rate, uint32_t channels, int exact,
                           uint32_t *state) {
  telosnex_ffmpeg_audio_decoder *decoder = NULL;
  telosnex_ffmpeg_seekable_info info;
  memset(&info, 0xa5, sizeof(info));
  const int32_t status = telosnex_ffmpeg_audio_decoder_open_seekable(
      input, length, rate, channels, &decoder, &info);
  CHECK(known_audio_status(status));
  CHECK((status == TELOSNEX_FFMPEG_OK) == (decoder != NULL));
  if (status != TELOSNEX_FFMPEG_OK) return;
  CHECK(info.frames > 0 && (info.channels == 1 || info.channels == 2));
  const uint32_t frame_bytes = info.channels * 2;
  telosnex_ffmpeg_audio whole;
  CHECK(telosnex_ffmpeg_audio_decoder_read(decoder, info.frames, &whole) ==
        TELOSNEX_FFMPEG_OK);
  CHECK(whole.length == info.frames * frame_bytes);
  for (int i = 0; i < 12; i++) {
    const uint32_t frame = i == 0 ? info.frames
                                  : fuzz_next(state) % info.frames;
    telosnex_ffmpeg_audio piece;
    CHECK(telosnex_ffmpeg_audio_decoder_seek(decoder, frame) ==
          TELOSNEX_FFMPEG_OK);
    CHECK(telosnex_ffmpeg_audio_decoder_read(decoder, 3000, &piece) ==
          TELOSNEX_FFMPEG_OK);
    const uint32_t rest = info.frames - frame;
    CHECK(piece.length == (rest < 3000 ? rest : 3000) * frame_bytes);
    CHECK(!exact || piece.length == 0 ||
          memcmp(piece.data, whole.data + (size_t)frame * frame_bytes,
                 piece.length) == 0);
    telosnex_ffmpeg_audio_release(&piece);
  }
  CHECK(telosnex_ffmpeg_audio_decoder_seek(decoder, info.frames + 1) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  telosnex_ffmpeg_audio_release(&whole);
  telosnex_ffmpeg_audio_decoder_release(decoder);
}

// With TELOSNEX_FFMPEG_TEST_MP3: seeks in that file and in corrupt copies.
static void check_seekable_mp3(int mutation_cases) {
  const char *path = getenv("TELOSNEX_FFMPEG_TEST_MP3");
  if (path == NULL) return;
  FILE *file = fopen(path, "rb");
  CHECK(file != NULL);
  fseek(file, 0, SEEK_END);
  const uint32_t length = (uint32_t)ftell(file);
  rewind(file);
  uint8_t *mp3 = (uint8_t *)malloc(length);
  uint8_t *copy = (uint8_t *)malloc(length);
  CHECK(mp3 != NULL && copy != NULL);
  CHECK(fread(mp3, 1, length, file) == length);
  fclose(file);
  uint32_t state = 0x5eed;
  check_seekable(mp3, length, 0, 0, 1, &state);
  check_seekable(mp3, length, 48000, 2, 1, &state);
  check_seekable(mp3, length, 16000, 1, 1, &state);
  for (int i = 0; i < mutation_cases; i++) {
    memcpy(copy, mp3, length);
    const uint32_t mutations = 1 + fuzz_next(&state) % 64;
    for (uint32_t k = 0; k < mutations; k++) {
      copy[fuzz_next(&state) % length] ^= (uint8_t)(1 + fuzz_next(&state) % 255);
    }
    // An exact heap copy, so a sanitizer sees a read past the input.
    const uint32_t cut = i % 3 == 0 ? 1 + fuzz_next(&state) % length : length;
    uint8_t *trimmed = (uint8_t *)malloc(cut);
    CHECK(trimmed != NULL);
    memcpy(trimmed, copy, cut);
    check_seekable(trimmed, cut, i % 2 == 0 ? 0 : 48000, 0, 0, &state);
    free(trimmed);
  }
  printf("  seekable MP3: %d corrupt copies\n", mutation_cases);
  free(copy);
  free(mp3);
}

static void check_audio(int mutation_cases) {
  uint32_t wav_length;
  uint8_t *wav = make_wav(1, &wav_length);
  telosnex_ffmpeg_audio audio = {0};

  CHECK(telosnex_ffmpeg_decode_audio_pcm16(wav, wav_length, 16000, 1, 0,
                                           &audio) == TELOSNEX_FFMPEG_OK);
  CHECK(audio.codec == TELOSNEX_FFMPEG_AUDIO_CODEC_PCM &&
        audio.sample_rate == 16000 && audio.channels == 1 &&
        audio.source_sample_rate == 11025 && audio.source_channels == 1 &&
        audio.truncated == 0);
  // One second, give or take the resampler's edges.
  CHECK(audio.length >= 31000 && audio.length <= 33000);
  telosnex_ffmpeg_audio_release(&audio);
  telosnex_ffmpeg_audio_release(&audio);
  check_audio_empty(&audio);

  CHECK(telosnex_ffmpeg_decode_audio_pcm16(kAdtsAacTone, sizeof(kAdtsAacTone),
                                           8000, 2, 0, &audio) ==
        TELOSNEX_FFMPEG_OK);
  CHECK(audio.codec == TELOSNEX_FFMPEG_AUDIO_CODEC_AAC &&
        audio.sample_rate == 8000 && audio.channels == 2 &&
        audio.source_sample_rate == 22050 && audio.source_channels == 1);
  // 0.4 s of tone plus the AAC priming and padding, at 8000 Hz stereo.
  CHECK(audio.length >= 4 * 3000 && audio.length <= 4 * 5000);
  int64_t energy = 0;
  const int16_t *pcm = (const int16_t *)audio.data;
  for (uint32_t i = 0; i < audio.length / 2; i++) energy += pcm[i] < 0 ? -pcm[i] : pcm[i];
  CHECK(energy / (audio.length / 2) > 1000);
  telosnex_ffmpeg_audio_release(&audio);

  // max_seconds cuts three seconds at exactly one, and keeps all of them
  // under a longer limit.
  uint32_t long_length;
  uint8_t *long_wav = make_wav(3, &long_length);
  CHECK(telosnex_ffmpeg_decode_audio_pcm16(long_wav, long_length, 16000, 1, 1,
                                           &audio) == TELOSNEX_FFMPEG_OK);
  CHECK(audio.truncated == 1 && audio.length == 32000);
  telosnex_ffmpeg_audio_release(&audio);
  CHECK(telosnex_ffmpeg_decode_audio_pcm16(long_wav, long_length, 16000, 1, 5,
                                           &audio) == TELOSNEX_FFMPEG_OK);
  CHECK(audio.truncated == 0 && audio.length >= 95000);
  telosnex_ffmpeg_audio_release(&audio);
  free(long_wav);

  check_audio_pieces(wav, wav_length, 16000, 1, 1000);
  check_audio_pieces(wav, wav_length, 16000, 1, 1);
  check_audio_pieces(wav, wav_length, 8000, 2, 100000);
  check_audio_pieces(kAdtsAacTone, sizeof(kAdtsAacTone), 16000, 1, 777);
  telosnex_ffmpeg_audio_decoder *decoder = NULL;
  telosnex_ffmpeg_audio_stream_info info;
  CHECK(telosnex_ffmpeg_audio_decoder_open(wav, wav_length, 16000, 1, &decoder,
                                           &info) == TELOSNEX_FFMPEG_OK);
  CHECK(info.codec == TELOSNEX_FFMPEG_AUDIO_CODEC_PCM &&
        info.duration_ms >= 990 && info.duration_ms <= 1010);
  CHECK(telosnex_ffmpeg_audio_decoder_read(decoder, 0, &audio) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  CHECK(telosnex_ffmpeg_audio_decoder_read(decoder, 0x80000000u, &audio) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  CHECK(telosnex_ffmpeg_audio_decoder_read(decoder, 100, NULL) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  telosnex_ffmpeg_audio_decoder_release(decoder);
  telosnex_ffmpeg_audio_decoder_release(NULL);
  CHECK(telosnex_ffmpeg_audio_decoder_open(wav, wav_length, 16000, 3, &decoder,
                                           &info) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  CHECK(decoder == NULL);
  CHECK(telosnex_ffmpeg_audio_decoder_open(wav, wav_length, 16000, 1, NULL,
                                           &info) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);

  memset(&audio, 0xa5, sizeof(audio));
  CHECK(telosnex_ffmpeg_decode_audio_pcm16(NULL, 1, 16000, 1, 0, &audio) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  check_audio_empty(&audio);
  CHECK(audio.codec == 0);
  CHECK(telosnex_ffmpeg_decode_audio_pcm16(wav, wav_length, 7999, 1, 0,
                                           &audio) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  CHECK(telosnex_ffmpeg_decode_audio_pcm16(wav, wav_length, 16000, 3, 0,
                                           &audio) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  CHECK(telosnex_ffmpeg_decode_audio_pcm16(wav, wav_length, 16000, 1, 0,
                                           NULL) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  const uint8_t not_audio[] = "this is not an audio file at all";
  CHECK(telosnex_ffmpeg_decode_audio_pcm16(not_audio, sizeof(not_audio), 16000,
                                           1, 0, &audio) ==
        TELOSNEX_FFMPEG_ERROR_NOT_AUDIO);
  check_audio_empty(&audio);

  uint32_t state = 0x6a09e667u;
  const uint8_t *sources[] = {wav, kAdtsAacTone};
  const uint32_t lengths[] = {wav_length, (uint32_t)sizeof(kAdtsAacTone)};
  uint8_t *mutation = (uint8_t *)malloc(wav_length);
  CHECK(mutation != NULL);
  for (int i = 0; i < mutation_cases; i++) {
    const int source = i % 2;
    uint32_t length = lengths[source];
    memcpy(mutation, sources[source], length);
    if (fuzz_next(&state) % 3 == 0) length = 1 + fuzz_next(&state) % length;
    const uint32_t flips = 1 + fuzz_next(&state) % 16;
    for (uint32_t f = 0; f < flips; f++) {
      mutation[fuzz_next(&state) % length] ^= (uint8_t)(1 + fuzz_next(&state) % 255);
    }
    memset(&audio, 0xa5, sizeof(audio));
    const int32_t status = telosnex_ffmpeg_decode_audio_pcm16(
        mutation, length, 16000, 1 + (uint32_t)(i % 2), 0, &audio);
    CHECK(known_audio_status(status));
    if (status == TELOSNEX_FFMPEG_OK) {
      CHECK(audio.data != NULL && audio.length > 0 &&
            audio.length % (2 * audio.channels) == 0);
    } else {
      check_audio_empty(&audio);
    }
    telosnex_ffmpeg_audio_release(&audio);
    check_audio_empty(&audio);
    if (i % 4 == 0) {
      check_audio_pieces(mutation, length, 16000, 1 + (uint32_t)(i % 2),
                         // Not fuzz_next: the mutations stay as they were.
                         1 + ((uint32_t)i * 2654435761u) % 5000);
    }
  }
  free(mutation);
  free(wav);
}

static void check_image_zero(const telosnex_ffmpeg_image *image) {
  CHECK(image->data == NULL && image->length == 0 && image->width == 0 &&
        image->height == 0 && image->stride == 0 && image->pixel_format == 0);
}

static void check_buffer_zero(const telosnex_ffmpeg_buffer *buffer) {
  CHECK(buffer->data == NULL && buffer->length == 0);
}

static void check_encoded_zero(const telosnex_ffmpeg_encoded_image *image) {
  CHECK(image->data == NULL && image->length == 0 && image->width == 0 &&
        image->height == 0 && image->format == 0);
}

static telosnex_ffmpeg_transcode_options png_options(void) {
  telosnex_ffmpeg_transcode_options options;
  memset(&options, 0, sizeof(options));
  options.output_format = TELOSNEX_FFMPEG_IMAGE_FORMAT_PNG;
  options.apply_orientation = 1;
  options.jpeg_quality = 80;
  options.jpeg_chroma = TELOSNEX_FFMPEG_JPEG_CHROMA_420;
  options.jpeg_background_argb = 0xffffffffu;
  options.png_compression_level = 6;
  return options;
}

int main(int argc, char **argv) {
  const int quick = argc == 2 && strcmp(argv[1], "--quick") == 0;
  const int descriptor_cases = quick ? 256 : 4096;
  const int option_cases = quick ? 64 : 1024;
  const int mutation_cases = quick ? 64 : 1024;
  CHECK(telosnex_ffmpeg_abi_version() == TELOSNEX_FFMPEG_ABI_VERSION);
  CHECK(telosnex_ffmpeg_has_ffmpeg() == 1);
  CHECK(strstr(telosnex_ffmpeg_build_info(), "telosnex_ffmpeg ABI 5") != NULL);

  enum { width = 17, height = 13, stride = width * 4 + 11 };
  uint8_t rgba[stride * height];
  memset(rgba, 0xa5, sizeof(rgba));
  for (uint32_t y = 0; y < height; y++) {
    for (uint32_t x = 0; x < width; x++) {
      uint8_t *pixel = rgba + y * stride + x * 4;
      pixel[0] = (uint8_t)(x * 13 + y * 3);
      pixel[1] = (uint8_t)(x * 5 + y * 17);
      pixel[2] = (uint8_t)(x * 19 + y * 7);
      pixel[3] = (uint8_t)(255 - ((x + y) % 5) * 31);
    }
  }

  telosnex_ffmpeg_buffer png = {0};
  CHECK(telosnex_ffmpeg_encode_png_rgba(rgba, sizeof(rgba), width, height, stride,
                                     6, &png) == TELOSNEX_FFMPEG_OK);
  CHECK(png.data != NULL && png.length > 32);
  uint8_t *canonical_png = (uint8_t *)malloc(png.length);
  CHECK(canonical_png != NULL);
  memcpy(canonical_png, png.data, png.length);
  const uint32_t canonical_png_length = png.length;

  telosnex_ffmpeg_image_info info;
  CHECK(telosnex_ffmpeg_probe_image(png.data, png.length, &info) ==
        TELOSNEX_FFMPEG_OK);
  CHECK(info.format == TELOSNEX_FFMPEG_IMAGE_FORMAT_PNG && info.width == width &&
        info.height == height && info.orientation == TELOSNEX_FFMPEG_ORIENTATION_NORMAL);

  telosnex_ffmpeg_image decoded = {0};
  CHECK(telosnex_ffmpeg_decode_image_rgba(png.data, png.length, 0, 0, &decoded) ==
        TELOSNEX_FFMPEG_OK);
  CHECK(decoded.width == width && decoded.height == height &&
        decoded.stride == width * 4 &&
        decoded.pixel_format == TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888);
  for (uint32_t y = 0; y < height; y++) {
    CHECK(memcmp(decoded.data + y * decoded.stride, rgba + y * stride,
                 width * 4) == 0);
  }
  telosnex_ffmpeg_image_release(&decoded);
  telosnex_ffmpeg_image_release(&decoded);
  check_image_zero(&decoded);

  for (uint32_t alpha_mode = TELOSNEX_FFMPEG_BOX_ALPHA_INCLUDE;
       alpha_mode <= TELOSNEX_FFMPEG_BOX_ALPHA_OPAQUE_ONLY; alpha_mode++) {
    CHECK(telosnex_ffmpeg_decode_image_rgba_box_average(png.data, png.length, 7,
                                                     alpha_mode, &decoded) ==
          TELOSNEX_FFMPEG_OK);
    CHECK(decoded.width == 7 && decoded.height == 5 && decoded.stride == 28 &&
          decoded.pixel_format == TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888);
    for (uint32_t destination_y = 0; destination_y < decoded.height;
         destination_y++) {
      const uint32_t source_y_start =
          (destination_y * height + decoded.height - 1) / decoded.height;
      const uint32_t source_y_end =
          ((destination_y + 1) * height + decoded.height - 1) / decoded.height;
      for (uint32_t destination_x = 0; destination_x < decoded.width;
           destination_x++) {
        const uint32_t source_x_start =
            (destination_x * width + decoded.width - 1) / decoded.width;
        const uint32_t source_x_end =
            ((destination_x + 1) * width + decoded.width - 1) / decoded.width;
        uint64_t sums[4] = {0, 0, 0, 0};
        uint64_t count = 0;
        for (uint32_t source_y = source_y_start; source_y < source_y_end;
             source_y++) {
          for (uint32_t source_x = source_x_start; source_x < source_x_end;
               source_x++) {
            const uint8_t *pixel = rgba + source_y * stride + source_x * 4;
            if (alpha_mode == TELOSNEX_FFMPEG_BOX_ALPHA_OPAQUE_ONLY &&
                pixel[3] != 255) {
              continue;
            }
            for (uint32_t channel = 0; channel < 4; channel++) {
              sums[channel] += pixel[channel];
            }
            count++;
          }
        }
        const uint8_t *actual =
            decoded.data + destination_y * decoded.stride + destination_x * 4;
        if (count == 0) {
          CHECK(actual[0] == 0 && actual[1] == 0 && actual[2] == 0 &&
                actual[3] == 0);
          continue;
        }
        const uint64_t half = count >> 1;
        CHECK(actual[0] == (uint8_t)((sums[0] + half) / count));
        CHECK(actual[1] == (uint8_t)((sums[1] + half) / count));
        CHECK(actual[2] == (uint8_t)((sums[2] + half) / count));
        CHECK(actual[3] == (alpha_mode == TELOSNEX_FFMPEG_BOX_ALPHA_OPAQUE_ONLY
                                ? 255
                                : (uint8_t)((sums[3] + half) / count)));
      }
    }
    telosnex_ffmpeg_image_release(&decoded);
  }

  telosnex_ffmpeg_buffer jpeg = {0};
  CHECK(telosnex_ffmpeg_encode_jpeg_rgba(
            rgba, sizeof(rgba), width, height, stride, 92,
            TELOSNEX_FFMPEG_JPEG_CHROMA_444, 0xff102030u, &jpeg) ==
        TELOSNEX_FFMPEG_OK);
  CHECK(jpeg.data != NULL && jpeg.length > 32);
  CHECK(telosnex_ffmpeg_decode_image_rgba(jpeg.data, jpeg.length, 9, 9, &decoded) ==
        TELOSNEX_FFMPEG_OK);
  CHECK(decoded.width == 9 && decoded.height == 6);
  telosnex_ffmpeg_image_release(&decoded);

  telosnex_ffmpeg_transcode_options options = png_options();
  options.max_width = 11;
  telosnex_ffmpeg_encoded_image transcoded = {0};
  CHECK(telosnex_ffmpeg_transcode_image(png.data, png.length, &options,
                                     &transcoded) == TELOSNEX_FFMPEG_OK);
  CHECK(transcoded.data != NULL && transcoded.width == 11 &&
        transcoded.height == 8 &&
        transcoded.format == TELOSNEX_FFMPEG_IMAGE_FORMAT_PNG);
  telosnex_ffmpeg_encoded_image_release(&transcoded);
  telosnex_ffmpeg_encoded_image_release(&transcoded);
  check_encoded_zero(&transcoded);

  memset(&decoded, 0xa5, sizeof(decoded));
  CHECK(telosnex_ffmpeg_decode_image_rgba(NULL, 1, 0, 0, &decoded) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  check_image_zero(&decoded);
  memset(&info, 0xa5, sizeof(info));
  CHECK(telosnex_ffmpeg_probe_image(NULL, 1, &info) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  CHECK(info.format == 0 && info.width == 0 && info.height == 0);
  memset(&transcoded, 0xa5, sizeof(transcoded));
  CHECK(telosnex_ffmpeg_transcode_image(png.data, png.length, NULL, &transcoded) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  check_encoded_zero(&transcoded);

  // Scaling: an exact crop copies; every filter fills the output.
  telosnex_ffmpeg_image scaled = {0};
  CHECK(telosnex_ffmpeg_scale_rgba(rgba, sizeof(rgba), width, height, stride, 3, 2,
                                5, 4, 5, 4, TELOSNEX_FFMPEG_SCALE_FILTER_LANCZOS,
                                &scaled) == TELOSNEX_FFMPEG_OK);
  CHECK(scaled.width == 5 && scaled.height == 4 && scaled.stride == 20 &&
        scaled.pixel_format == TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888);
  for (uint32_t y = 0; y < 4; y++) {
    CHECK(memcmp(scaled.data + y * 20, rgba + (y + 2) * stride + 3 * 4, 20) ==
          0);
  }
  telosnex_ffmpeg_image_release(&scaled);
  for (uint32_t filter = TELOSNEX_FFMPEG_SCALE_FILTER_AREA;
       filter <= TELOSNEX_FFMPEG_SCALE_FILTER_LANCZOS; filter++) {
    CHECK(telosnex_ffmpeg_scale_rgba(rgba, sizeof(rgba), width, height, stride, 0,
                                  0, 0, 0, 7, 23, filter, &scaled) ==
          TELOSNEX_FFMPEG_OK);
    CHECK(scaled.width == 7 && scaled.height == 23 && scaled.stride == 28 &&
          scaled.length == 7 * 23 * 4);
    telosnex_ffmpeg_image_release(&scaled);
    check_image_zero(&scaled);
  }
  const uint32_t bad_scales[][7] = {
      // crop x, y, width, height; output width, height; filter
      {0, 0, 0, 0, 0, 4, 0},          {0, 0, 0, 0, 4, 0, 0},
      {0, 0, 0, 0, 4, 4, 4},          {1, 0, 0, 0, 4, 4, 0},
      {0, 0, 1, 0, 4, 4, 0},          {0, 0, width + 1, 1, 4, 4, 0},
      {width, 0, 1, 1, 4, 4, 0},      {0, height - 1, 1, 2, 4, 4, 0},
      {0, 0, 0, 0, 0x40000000u, 1, 0}, {0, 0, 0, 0, 20000, 20000, 0},
  };
  for (size_t index = 0; index < sizeof(bad_scales) / sizeof(bad_scales[0]);
       index++) {
    const uint32_t *bad = bad_scales[index];
    memset(&scaled, 0xa5, sizeof(scaled));
    CHECK(telosnex_ffmpeg_scale_rgba(rgba, sizeof(rgba), width, height, stride,
                                  bad[0], bad[1], bad[2], bad[3], bad[4],
                                  bad[5], bad[6], &scaled) ==
          TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
    check_image_zero(&scaled);
  }
  memset(&scaled, 0xa5, sizeof(scaled));
  CHECK(telosnex_ffmpeg_scale_rgba(rgba, sizeof(rgba) - 1, width, height, stride,
                                0, 0, 0, 0, 4, 4, 0, &scaled) ==
        TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
  check_image_zero(&scaled);

  uint32_t state = 0xc001d00du;
  uint8_t tiny[64];
  memset(tiny, 0x5a, sizeof(tiny));
  for (int iteration = 0; iteration < descriptor_cases; iteration++) {
    const uint32_t hostile_width = 1u + fuzz_next(&state);
    const uint32_t hostile_height = 1u + fuzz_next(&state);
    const uint32_t hostile_stride = fuzz_next(&state);
    telosnex_ffmpeg_buffer output;
    memset(&output, 0xa5, sizeof(output));
    CHECK(telosnex_ffmpeg_encode_png_rgba(
              tiny, sizeof(tiny), hostile_width, hostile_height, hostile_stride,
              fuzz_next(&state) % 10, &output) ==
          TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
    check_buffer_zero(&output);
    telosnex_ffmpeg_buffer_release(&output);
    telosnex_ffmpeg_image scaled_output;
    memset(&scaled_output, 0xa5, sizeof(scaled_output));
    CHECK(telosnex_ffmpeg_scale_rgba(tiny, sizeof(tiny), hostile_width,
                                  hostile_height, hostile_stride, 0, 0, 0, 0,
                                  1 + fuzz_next(&state) % 64,
                                  1 + fuzz_next(&state) % 64,
                                  fuzz_next(&state) % 4, &scaled_output) ==
          TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
    check_image_zero(&scaled_output);
  }

  for (int iteration = 0; iteration < option_cases; iteration++) {
    options = png_options();
    switch (iteration % 9) {
      case 0: options.output_format = TELOSNEX_FFMPEG_IMAGE_FORMAT_UNKNOWN; break;
      case 1: options.apply_orientation = 2; break;
      case 2: options.crop_width = 1; break;
      case 3: options.jpeg_quality = 0; break;
      case 4: options.jpeg_chroma = 2; break;
      case 5: options.scale_filter = 4; break;
      case 6: options.flatten = 2; break;
      case 7: options.exact_size = 1; break;
      default: options.png_compression_level = 10; break;
    }
    memset(&transcoded, 0xa5, sizeof(transcoded));
    CHECK(telosnex_ffmpeg_transcode_image(canonical_png, canonical_png_length,
                                       &options, &transcoded) ==
          TELOSNEX_FFMPEG_ERROR_INVALID_ARGUMENT);
    check_encoded_zero(&transcoded);
    telosnex_ffmpeg_encoded_image_release(&transcoded);
  }

  uint8_t *mutation = (uint8_t *)malloc(canonical_png_length);
  CHECK(mutation != NULL);
  for (int iteration = 0; iteration < mutation_cases; iteration++) {
    memcpy(mutation, canonical_png, canonical_png_length);
    const uint32_t mutations = 1 + fuzz_next(&state) % 4;
    for (uint32_t index = 0; index < mutations; index++) {
      const uint32_t offset = fuzz_next(&state) % canonical_png_length;
      mutation[offset] ^= (uint8_t)(1u << (fuzz_next(&state) & 7));
    }
    const uint32_t length = (iteration & 1)
                                ? 1 + fuzz_next(&state) % canonical_png_length
                                : canonical_png_length;
    memset(&info, 0xa5, sizeof(info));
    const int32_t probe_status = telosnex_ffmpeg_probe_image(mutation, length, &info);
    CHECK(known_malformed_status(probe_status));
    if (probe_status == TELOSNEX_FFMPEG_OK) {
      CHECK(info.format != TELOSNEX_FFMPEG_IMAGE_FORMAT_UNKNOWN && info.width > 0 &&
            info.height > 0 && info.orientation >= 1 && info.orientation <= 8);
    } else {
      CHECK(info.format == 0 && info.width == 0 && info.height == 0);
    }
    memset(&decoded, 0xa5, sizeof(decoded));
    const int32_t decode_status =
        telosnex_ffmpeg_decode_image_rgba(mutation, length, 31, 29, &decoded);
    CHECK(known_malformed_status(decode_status));
    if (decode_status == TELOSNEX_FFMPEG_OK) {
      CHECK(decoded.data != NULL && decoded.width > 0 && decoded.height > 0 &&
            decoded.width <= 31 && decoded.height <= 29 &&
            decoded.stride >= decoded.width * 4 &&
            decoded.length >= decoded.stride * decoded.height &&
            decoded.pixel_format == TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888);
    } else {
      check_image_zero(&decoded);
    }
    telosnex_ffmpeg_image_release(&decoded);
    check_image_zero(&decoded);
  }

  free(mutation);
  free(canonical_png);
  telosnex_ffmpeg_buffer_release(&jpeg);
  telosnex_ffmpeg_buffer_release(&png);
  telosnex_ffmpeg_buffer_release(&jpeg);
  telosnex_ffmpeg_buffer_release(&png);
  check_buffer_zero(&jpeg);
  check_buffer_zero(&png);
  check_audio(mutation_cases);
  check_seekable_mp3(mutation_cases);
  printf("  positive PNG/JPEG/probe/decode/transcode ownership checks\n");
  printf("  audio: WAV and AAC-LC decode, %d malformed cases\n", mutation_cases);
  printf("  malformed boundary corpus: %d deterministic cases\n",
         descriptor_cases + option_cases + mutation_cases);
  printf("PASS: telosnex_ffmpeg ABI boundary suite\n");
  return 0;
}
