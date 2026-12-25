import 'dart:typed_data';

import '../models.dart';
import 'backend.dart';

Uint8List snapshotBytes(Uint8List bytes) => bytes;

Future<AudioDecoderBackend> openAudioFile(
  String path,
  int sampleRate,
  int channels,
) => throw UnsupportedError('File paths require a native platform');

Future<SeekableAudioBackend> openSeekableAudio(
  Uint8List encoded,
  int sampleRate,
  int channels,
) => throw const FfmpegException(-5, 'Unsupported platform');

Future<FfmpegBackend> loadBackend() async => const _UnsupportedBackend();

final class _UnsupportedBackend implements FfmpegBackend {
  const _UnsupportedBackend();

  @override
  FfmpegCapabilities get capabilities => const FfmpegCapabilities(
    runtime: FfmpegRuntime.unsupported,
    abiVersion: 0,
    buildInfo: 'No telosnex_ffmpeg backend for this platform',
    canDecodeImage: false,
  );

  @override
  Future<ImageInfo> probeImage(Uint8List encoded) =>
      throw const FfmpegException(-5, 'Unsupported platform');

  @override
  Future<RgbaImage> decodeImage(
    Uint8List encoded, {
    required int maxWidth,
    required int maxHeight,
  }) => throw const FfmpegException(-5, 'Unsupported platform');

  @override
  Future<RgbaImage> decodeImageBoxAverage(
    Uint8List encoded, {
    required int maxDimension,
    required BoxAverageAlphaMode alphaMode,
  }) => throw const FfmpegException(-5, 'Unsupported platform');

  @override
  Future<Uint8List> encodeJpeg(
    RgbaImage image, {
    required int quality,
    required JpegChroma chroma,
    required int backgroundColor,
  }) => throw const FfmpegException(-5, 'Unsupported platform');

  @override
  Future<Uint8List> encodePng(
    RgbaImage image, {
    required int compressionLevel,
  }) => throw const FfmpegException(-5, 'Unsupported platform');

  @override
  Future<RgbaImage> scaleImage(
    RgbaImage image, {
    required ImageCrop? crop,
    required int width,
    required int height,
    required ScaleFilter filter,
  }) => throw const FfmpegException(-5, 'Unsupported platform');

  @override
  Future<PcmAudio> decodeAudio(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
    required int maxSeconds,
  }) => throw const FfmpegException(-5, 'Unsupported platform');

  @override
  Future<AudioDecoderBackend> openAudioDecoder(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
  }) => throw const FfmpegException(-5, 'Unsupported platform');

  @override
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
  }) => throw const FfmpegException(-5, 'Unsupported platform');
}

Future<OpusBackend> openOpus({required bool encode}) async =>
    throw UnsupportedError('Opus needs native FFI or a browser Worker');
