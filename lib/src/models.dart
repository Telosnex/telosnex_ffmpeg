import 'dart:typed_data';

/// Execution engine behind [TelosnexFfmpeg].
enum FfmpegRuntime {
  /// A code asset called through `dart:ffi`.
  native,

  /// A separately instantiated linear-memory Wasm module.
  webAssembly,

  /// No supported backend exists on this platform.
  unsupported,
}

/// Runtime information discovered while loading the package.
final class FfmpegCapabilities {
  const FfmpegCapabilities({
    required this.runtime,
    required this.abiVersion,
    required this.buildInfo,
    required this.canDecodeImage,
  });

  final FfmpegRuntime runtime;
  final int abiVersion;
  final String buildInfo;

  /// Whether this build can probe and decode encoded image bytes.
  final bool canDecodeImage;

  /// Whether this build can encode RGBA8888 pixels as JPEG.
  bool get canEncodeJpeg => canDecodeImage;

  /// Whether this build can encode RGBA8888 pixels as PNG.
  bool get canEncodePng => canDecodeImage;

  /// Whether this build can decode audio to PCM.
  bool get canDecodeAudio => canDecodeImage;

  @override
  String toString() =>
      'FfmpegCapabilities(runtime: $runtime, abiVersion: $abiVersion, '
      'canDecodeImage: $canDecodeImage, canEncodeJpeg: $canEncodeJpeg, '
      'canEncodePng: $canEncodePng, canDecodeAudio: $canDecodeAudio, '
      'buildInfo: $buildInfo)';
}

/// Encoded image formats recognized by the reduced build.
enum ImageFormat {
  unknown(0),
  jpeg(1),
  png(2),
  apng(3),
  webp(4),
  gif(5),
  bmp(6),
  tiff(7),
  avif(8),
  psd(9),
  ico(10);

  const ImageFormat(this.wireValue);

  final int wireValue;

  static ImageFormat fromWireValue(int value) => switch (value) {
    0 => unknown,
    1 => jpeg,
    2 => png,
    3 => apng,
    4 => webp,
    5 => gif,
    6 => bmp,
    7 => tiff,
    8 => avif,
    9 => psd,
    10 => ico,
    _ => throw ArgumentError.value(value, 'value', 'unknown image format'),
  };
}

/// The transform described by the EXIF Orientation tag.
enum ImageOrientation {
  normal(1),
  flipHorizontal(2),
  rotate180(3),
  flipVertical(4),
  transpose(5),
  rotate90(6),
  transverse(7),
  rotate270(8);

  const ImageOrientation(this.wireValue);

  final int wireValue;

  static ImageOrientation fromWireValue(int value) => switch (value) {
    1 => normal,
    2 => flipHorizontal,
    3 => rotate180,
    4 => flipVertical,
    5 => transpose,
    6 => rotate90,
    7 => transverse,
    8 => rotate270,
    _ => throw ArgumentError.value(value, 'value', 'unknown orientation'),
  };
}

/// JPEG chroma resolution.
enum JpegChroma {
  /// One chroma pair per 2×2 luma block; compact and well suited to photos.
  yuv420(0),

  /// Full chroma at every pixel; preferred for screenshots and colored text.
  yuv444(1);

  const JpegChroma(this.wireValue);

  final int wireValue;
}

/// The resampling filter of [TelosnexFfmpeg.scaleImage] and
/// [TelosnexFfmpeg.transcodeImage].
enum ScaleFilter {
  /// Averages the source pixels each output pixel covers. Good for large
  /// reductions; softer than [lanczos].
  area(0),
  bilinear(1),
  bicubic(2),

  /// The sharpest. May ring slightly at hard edges.
  lanczos(3);

  const ScaleFilter(this.wireValue);

  final int wireValue;
}

/// How deterministic box averaging handles source alpha.
enum BoxAverageAlphaMode {
  /// Average red, green, blue, and alpha from every source pixel.
  include(0),

  /// Include only pixels whose alpha is exactly 255.
  ///
  /// Output cells containing retained samples are opaque. Cells without an
  /// opaque source sample remain transparent black. This is useful when the
  /// result feeds color extraction and hidden RGB must not affect the palette.
  opaqueOnly(1);

  const BoxAverageAlphaMode(this.wireValue);

  final int wireValue;
}

/// Image metadata obtained without materializing decoded pixels.
final class ImageInfo {
  const ImageInfo({
    required this.format,
    required this.width,
    required this.height,
    required this.displayWidth,
    required this.displayHeight,
    required this.orientation,
    required this.frameCount,
    required this.hasAlpha,
  });

  final ImageFormat format;

  /// Coded dimensions before applying [orientation].
  final int width;
  final int height;

  /// Dimensions after applying [orientation].
  final int displayWidth;
  final int displayHeight;

  final ImageOrientation orientation;

  /// Advertised frame count, or zero when the container does not provide one.
  final int frameCount;

  /// Whether alpha is present, or `null` when probing cannot determine it.
  final bool? hasAlpha;
}

/// A crop rectangle applied before fit-within scaling.
final class ImageCrop {
  const ImageCrop({
    required this.x,
    required this.y,
    required this.width,
    required this.height,
  }) : assert(x >= 0),
       assert(y >= 0),
       assert(width > 0),
       assert(height > 0);

  final int x;
  final int y;
  final int width;
  final int height;
}

/// A solid RGBA rectangle written into decoded pixels before encoding.
///
/// Coordinates are post-orientation when orientation is enabled. [color] is
/// `0xAARRGGBB`.
final class ImageFillRect {
  const ImageFillRect({
    required this.x,
    required this.y,
    required this.width,
    required this.height,
    required this.color,
  }) : assert(x >= 0),
       assert(y >= 0),
       assert(width > 0),
       assert(height > 0);

  final int x;
  final int y;
  final int width;
  final int height;
  final int color;
}

/// Output settings for [TelosnexFfmpeg.transcodeImage].
sealed class ImageOutput {
  const ImageOutput();

  const factory ImageOutput.jpeg({
    int quality,
    JpegChroma chroma,
    int backgroundColor,
  }) = JpegImageOutput;

  const factory ImageOutput.png({int compressionLevel}) = PngImageOutput;

  ImageFormat get format;
}

final class JpegImageOutput extends ImageOutput {
  const JpegImageOutput({
    this.quality = 80,
    this.chroma = JpegChroma.yuv420,
    this.backgroundColor = 0xffffffff,
  });

  final int quality;
  final JpegChroma chroma;

  /// Alpha-compositing background as `0xAARRGGBB`; its alpha byte is ignored.
  final int backgroundColor;

  @override
  ImageFormat get format => ImageFormat.jpeg;
}

final class PngImageOutput extends ImageOutput {
  const PngImageOutput({this.compressionLevel = 6});

  final int compressionLevel;

  @override
  ImageFormat get format => ImageFormat.png;
}

/// Encoded output and its post-transform dimensions.
final class EncodedImage {
  const EncodedImage({
    required this.bytes,
    required this.width,
    required this.height,
    required this.format,
  });

  final Uint8List bytes;
  final int width;
  final int height;
  final ImageFormat format;
}

/// Tightly packed RGBA8888 output.
final class RgbaImage {
  RgbaImage({
    required this.width,
    required this.height,
    required this.stride,
    required this.bytes,
  }) {
    if (width <= 0 || height <= 0 || stride < width * 4) {
      throw ArgumentError('Invalid RGBA image geometry');
    }
    if (bytes.length < stride * height) {
      throw ArgumentError('RGBA buffer is smaller than its geometry');
    }
  }

  final int width;
  final int height;
  final int stride;
  final Uint8List bytes;
}

/// Codec of the audio stream that [TelosnexFfmpeg.decodeAudio] decoded.
enum AudioCodec {
  unknown(0),

  /// AAC-LC. HE-AAC and HE-AAC v2 decode as their AAC-LC core.
  aac(1),
  mp3(2),
  opus(3),
  vorbis(4),
  flac(5),
  alac(6),

  /// Uncompressed or G.711 samples, such as in WAV, AIFF or CAF.
  pcm(7);

  const AudioCodec(this.wireValue);

  final int wireValue;

  static AudioCodec fromWireValue(int value) {
    for (final codec in values) {
      if (codec.wireValue == value) return codec;
    }
    return unknown;
  }
}

/// Decoded audio: interleaved signed 16-bit little-endian PCM.
final class PcmAudio {
  PcmAudio({
    required this.bytes,
    required this.sampleRate,
    required this.channels,
    required this.codec,
    required this.sourceSampleRate,
    required this.sourceChannels,
    required this.truncated,
  }) {
    if (sampleRate <= 0 || channels <= 0) {
      throw ArgumentError('Invalid PCM format');
    }
    if (bytes.length % (2 * channels) != 0) {
      throw ArgumentError('PCM buffer does not hold whole frames');
    }
  }

  /// Interleaved samples, two bytes each, little-endian.
  final Uint8List bytes;
  final int sampleRate;
  final int channels;

  /// Codec of the source stream.
  final AudioCodec codec;

  /// Sample rate that the decoder produced, before conversion. For HE-AAC
  /// this is the rate of the AAC-LC core: half the rate of the stream.
  final int sourceSampleRate;

  /// Channels that the decoder produced, before conversion. HE-AAC v2 decodes
  /// as mono.
  final int sourceChannels;

  /// Whether the `maxDuration` of [TelosnexFfmpeg.decodeAudio] stopped the
  /// decode before the end of the audio.
  final bool truncated;

  /// Number of samples per channel.
  int get frameCount => bytes.length ~/ (2 * channels);

  Duration get duration =>
      Duration(microseconds: frameCount * 1000000 ~/ sampleRate);
}

/// An error returned by the portable C ABI or Wasm equivalent.
final class FfmpegException implements Exception {
  const FfmpegException(this.status, this.message);

  final int status;
  final String message;

  @override
  String toString() => 'FfmpegException($status): $message';
}
