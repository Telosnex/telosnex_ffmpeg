import 'dart:typed_data';

import '../models.dart';

/// Internal contract implemented by native FFI and browser Wasm adapters.
abstract interface class FfmpegBackend {
  FfmpegCapabilities get capabilities;

  Future<ImageInfo> probeImage(Uint8List encoded);

  Future<RgbaImage> decodeImage(
    Uint8List encoded, {
    required int maxWidth,
    required int maxHeight,
  });

  Future<RgbaImage> decodeImageBoxAverage(
    Uint8List encoded, {
    required int maxDimension,
    required BoxAverageAlphaMode alphaMode,
  });

  Future<Uint8List> encodeJpeg(
    RgbaImage image, {
    required int quality,
    required JpegChroma chroma,
    required int backgroundColor,
  });

  Future<Uint8List> encodePng(RgbaImage image, {required int compressionLevel});

  Future<RgbaImage> scaleImage(
    RgbaImage image, {
    required ImageCrop? crop,
    required int width,
    required int height,
    required ScaleFilter filter,
  });

  Future<PcmAudio> decodeAudio(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
    required int maxSeconds,
  });

  /// Opens a decoder for [encoded], which the backend owns from now on.
  Future<AudioDecoderBackend> openAudioDecoder(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
  });

  Future<EncodedImage> transcodeImage(
    Uint8List encoded, {
    required ImageOutput output,
    required int maxWidth,
    required int maxHeight,
    required bool applyOrientation,
    required ImageCrop? crop,
    required ImageFillRect? fill,
    required bool passthroughIfUnchanged,
    required ScaleFilter filter,
    required int? backgroundColor,
    required bool exactSize,
  });
}

/// One open `telosnex_ffmpeg_audio_decoder`. Calls do not overlap.
abstract interface class AudioDecoderBackend {
  /// `telosnex_ffmpeg_audio_stream_info.codec`.
  int get codec;

  /// `telosnex_ffmpeg_audio_stream_info.duration_ms`: 0 when unknown.
  int get durationMs;

  /// `telosnex_ffmpeg_audio_decoder_read`: an empty [PcmAudio] at the end.
  Future<PcmAudio> read(int maxFrames);

  /// Frees the decoder and its input. Safe to call more than once.
  void release();
}

/// One open decoder of `telosnex_ffmpeg_audio_decoder_open_seekable`. Calls
/// do not overlap.
abstract interface class SeekableAudioBackend {
  int get codec;
  int get sampleRate;
  int get channels;
  int get frames;

  /// Seeks to [frame], then reads at most [maxFrames].
  Future<PcmAudio> read(int frame, int maxFrames);

  /// Frees the decoder and its input. Safe to call more than once.
  void release();
}

/// One serialized stream of raw voice packets.
abstract interface class OpusBackend {
  Future<Uint8List> process(Uint8List input);
  Future<void> release();
}
