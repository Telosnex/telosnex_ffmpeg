import 'dart:typed_data';

import 'backend/backend.dart';
import 'backend/backend_stub.dart'
    if (dart.library.ffi) 'backend/backend_native.dart'
    if (dart.library.js_interop) 'backend/backend_web.dart'
    as platform;
import 'models.dart';
import 'web_config.dart';

/// Cross-platform entry point for the reduced FFmpeg build.
///
/// The API is asynchronous on every platform. Native decoding runs on a helper
/// isolate; browser decoding runs in a Web Worker. Keeping that distinction
/// below this class avoids platform-specific call sites. Initialization is
/// lazy. Release streaming codecs when their session ends.
abstract final class TelosnexFfmpeg {
  /// A stateful 24 kHz mono voice encoder (32 kbit/s, complexity 5).
  /// Use one per stream and await release when finished.
  static Future<OpusEncoder> createOpusEncoder() async =>
      OpusEncoder._(await platform.openOpus(encode: true));

  /// A raw packet decoder with 24 kHz mono output. Not an Ogg reader.
  static Future<OpusDecoder> createOpusDecoder() async =>
      OpusDecoder._(await platform.openOpus(encode: false));

  static Future<FfmpegBackend>? _backend;

  static Future<FfmpegBackend> _getBackend() => _backend ??= _loadBackend();

  static Future<FfmpegBackend> _loadBackend() async {
    try {
      return await platform.loadBackend();
    } on Object {
      // A failed browser Worker URL or ABI check must not poison future loads.
      _backend = null;
      rethrow;
    }
  }

  /// Loads the shared backend if necessary and reports its capabilities.
  static Future<FfmpegCapabilities> get capabilities async =>
      (await _getBackend()).capabilities;

  /// Reads format, geometry, orientation, frame-count, and alpha metadata
  /// without allocating a decoded pixel buffer.
  static Future<ImageInfo> probeImage(Uint8List bytes) async {
    _validateEncodedBytes(bytes);
    final snapshot = platform.snapshotBytes(bytes);
    return (await _getBackend()).probeImage(snapshot);
  }

  /// Probes and decodes arbitrary encoded image [bytes] to RGBA8888.
  ///
  /// The first frame is returned for animated images. Passing zero for either
  /// maximum leaves that axis unconstrained; zero for both preserves the source
  /// dimensions. Images are never upscaled.
  ///
  /// Throws [FfmpegException] when the bytes are not a recognized image, the
  /// build does not include its decoder, or decoding fails.
  static Future<RgbaImage> decodeImage(
    Uint8List bytes, {
    int maxWidth = 0,
    int maxHeight = 0,
  }) async {
    _validateEncodedBytes(bytes);
    if (maxWidth < 0) throw ArgumentError.value(maxWidth, 'maxWidth');
    if (maxHeight < 0) throw ArgumentError.value(maxHeight, 'maxHeight');
    _validateUint32(maxWidth, 'maxWidth');
    _validateUint32(maxHeight, 'maxHeight');
    final snapshot = platform.snapshotBytes(bytes);
    return (await _getBackend()).decodeImage(
      snapshot,
      maxWidth: maxWidth,
      maxHeight: maxHeight,
    );
  }

  /// Decodes at full resolution, then performs deterministic integer-only box
  /// averaging while the full RGBA buffer remains in native/Wasm memory.
  ///
  /// Every source pixel belongs to exactly one destination cell. The result
  /// fits inside a [maxDimension] square without upscaling. Unlike
  /// [decodeImage]'s FFmpeg scaler, this operation has fixed cell boundaries
  /// and rounding semantics intended for stable color extraction.
  static Future<RgbaImage> decodeImageBoxAverage(
    Uint8List bytes, {
    required int maxDimension,
    BoxAverageAlphaMode alphaMode = BoxAverageAlphaMode.include,
  }) async {
    _validateEncodedBytes(bytes);
    if (maxDimension <= 0) {
      throw ArgumentError.value(
        maxDimension,
        'maxDimension',
        'must be positive',
      );
    }
    _validateUint32(maxDimension, 'maxDimension');
    final snapshot = platform.snapshotBytes(bytes);
    return (await _getBackend()).decodeImageBoxAverage(
      snapshot,
      maxDimension: maxDimension,
      alphaMode: alphaMode,
    );
  }

  /// Encodes RGBA8888 pixels as JPEG.
  ///
  /// [quality] ranges from 1 (lowest) to 100 (highest). JPEG cannot represent
  /// alpha, so pixels are composited onto [backgroundColor] before encoding.
  static Future<Uint8List> encodeJpeg(
    RgbaImage image, {
    int quality = 80,
    JpegChroma chroma = JpegChroma.yuv420,
    int backgroundColor = 0xffffffff,
  }) async {
    _validateEncodeImage(image);
    _validateJpegOptions(quality, backgroundColor);
    final snapshot = _snapshotImage(image);
    return (await _getBackend()).encodeJpeg(
      snapshot,
      quality: quality,
      chroma: chroma,
      backgroundColor: backgroundColor,
    );
  }

  /// Encodes RGBA8888 pixels as PNG while preserving alpha.
  ///
  /// [compressionLevel] ranges from 0 (fastest) to 9 (smallest).
  static Future<Uint8List> encodePng(
    RgbaImage image, {
    int compressionLevel = 6,
  }) async {
    _validateEncodeImage(image);
    _validatePngCompression(compressionLevel);
    final snapshot = _snapshotImage(image);
    return (await _getBackend()).encodePng(
      snapshot,
      compressionLevel: compressionLevel,
    );
  }

  /// Crops RGBA8888 pixels to [crop], or uses the whole image, then scales
  /// the result to exactly [width] x [height] with [filter].
  ///
  /// The output may be larger or smaller than the crop, and its aspect
  /// ratio may differ. Alpha is not premultiplied, so the colors of
  /// transparent pixels can bleed into their neighbors.
  static Future<RgbaImage> scaleImage(
    RgbaImage image, {
    required int width,
    required int height,
    ImageCrop? crop,
    ScaleFilter filter = ScaleFilter.lanczos,
  }) async {
    _validateEncodeImage(image);
    if (width <= 0) throw ArgumentError.value(width, 'width');
    if (height <= 0) throw ArgumentError.value(height, 'height');
    _validateUint32(width, 'width');
    _validateUint32(height, 'height');
    if (crop != null) _validateCrop(crop);
    final snapshot = _snapshotImage(image);
    return (await _getBackend()).scaleImage(
      snapshot,
      crop: crop,
      width: width,
      height: height,
      filter: filter,
    );
  }

  /// Decodes the first frame, optionally applies EXIF orientation, crops in
  /// post-orientation coordinates, performs fit-within scaling, and encodes—all
  /// within one native/Wasm call so RGBA pixels do not cross into Dart.
  ///
  /// [filter] is the resampling filter of the fit-within scaling. With a
  /// [backgroundColor] (`0xAARRGGBB`, its alpha byte is ignored), composites
  /// the pixels onto that color before scaling, so the output is opaque.
  /// [exactSize] scales to exactly [maxWidth] by [maxHeight], both positive,
  /// instead of fitting within them.
  static Future<EncodedImage> transcodeImage(
    Uint8List bytes, {
    required ImageOutput output,
    int maxWidth = 0,
    int maxHeight = 0,
    bool applyOrientation = true,
    ImageCrop? crop,
    bool passthroughIfUnchanged = false,
    ScaleFilter filter = ScaleFilter.area,
    int? backgroundColor,
    bool exactSize = false,
  }) async {
    _validateEncodedBytes(bytes);
    if (maxWidth < 0) throw ArgumentError.value(maxWidth, 'maxWidth');
    if (maxHeight < 0) throw ArgumentError.value(maxHeight, 'maxHeight');
    _validateUint32(maxWidth, 'maxWidth');
    _validateUint32(maxHeight, 'maxHeight');
    if (crop != null) _validateCrop(crop);
    if (exactSize && (maxWidth == 0 || maxHeight == 0)) {
      throw ArgumentError('exactSize needs a positive maxWidth and maxHeight');
    }
    if (backgroundColor != null) {
      _validateUint32(backgroundColor, 'backgroundColor');
    }
    _validateOutput(output);
    final snapshot = platform.snapshotBytes(bytes);
    return (await _getBackend()).transcodeImage(
      snapshot,
      output: output,
      maxWidth: maxWidth,
      maxHeight: maxHeight,
      applyOrientation: applyOrientation,
      crop: crop,
      fill: null,
      passthroughIfUnchanged: passthroughIfUnchanged,
      filter: filter,
      backgroundColor: backgroundColor,
      exactSize: exactSize,
    );
  }

  /// Decodes, fills one solid rectangle, and encodes in one native/Wasm call.
  ///
  /// The full-resolution RGBA intermediate never crosses into Dart. The fill
  /// is applied after optional orientation and before encoding, making this
  /// suitable for high-frequency screenshot redaction and masking.
  static Future<EncodedImage> fillRectangle(
    Uint8List bytes, {
    required ImageFillRect rectangle,
    required ImageOutput output,
    bool applyOrientation = false,
  }) async {
    _validateEncodedBytes(bytes);
    _validateFillRect(rectangle);
    _validateOutput(output);
    final snapshot = platform.snapshotBytes(bytes);
    return (await _getBackend()).transcodeImage(
      snapshot,
      output: output,
      maxWidth: 0,
      maxHeight: 0,
      applyOrientation: applyOrientation,
      crop: null,
      fill: rectangle,
      passthroughIfUnchanged: false,
      filter: ScaleFilter.area,
      backgroundColor: null,
      exactSize: false,
    );
  }

  static void _validateEncodedBytes(Uint8List bytes) {
    if (bytes.isEmpty) throw ArgumentError.value(bytes, 'bytes');
    _validateUint32(bytes.length, 'bytes.length');
  }

  static RgbaImage _snapshotImage(RgbaImage image) {
    final bytes = platform.snapshotBytes(image.bytes);
    if (identical(bytes, image.bytes)) return image;
    return RgbaImage(
      width: image.width,
      height: image.height,
      stride: image.stride,
      bytes: bytes,
    );
  }

  static void _validateJpegOptions(int quality, int backgroundColor) {
    if (quality < 1 || quality > 100) {
      throw ArgumentError.value(quality, 'quality', 'must be from 1 to 100');
    }
    _validateUint32(backgroundColor, 'backgroundColor');
  }

  static void _validateCrop(ImageCrop crop) {
    if (crop.x < 0 || crop.y < 0 || crop.width <= 0 || crop.height <= 0) {
      throw ArgumentError.value(crop, 'crop', 'must have positive geometry');
    }
    _validateUint32(crop.x, 'crop.x');
    _validateUint32(crop.y, 'crop.y');
    _validateUint32(crop.width, 'crop.width');
    _validateUint32(crop.height, 'crop.height');
  }

  static void _validateFillRect(ImageFillRect rectangle) {
    if (rectangle.x < 0 ||
        rectangle.y < 0 ||
        rectangle.width <= 0 ||
        rectangle.height <= 0) {
      throw ArgumentError.value(
        rectangle,
        'rectangle',
        'must have positive geometry',
      );
    }
    _validateUint32(rectangle.x, 'rectangle.x');
    _validateUint32(rectangle.y, 'rectangle.y');
    _validateUint32(rectangle.width, 'rectangle.width');
    _validateUint32(rectangle.height, 'rectangle.height');
    _validateUint32(rectangle.color, 'rectangle.color');
  }

  static void _validateOutput(ImageOutput output) {
    switch (output) {
      case JpegImageOutput():
        _validateJpegOptions(output.quality, output.backgroundColor);
      case PngImageOutput():
        _validatePngCompression(output.compressionLevel);
    }
  }

  /// Decodes the first audio stream of a file in memory to interleaved
  /// signed 16-bit little-endian PCM at [sampleRate] with [channels].
  ///
  /// Decodes MP3, Opus, Vorbis, FLAC, ALAC, PCM and AAC-LC in MP4/M4A, MP3,
  /// Ogg, Matroska/WebM, WAV, W64, FLAC, ADTS, AIFF and CAF. HE-AAC and
  /// HE-AAC v2 decode as their AAC-LC core: up to half the bandwidth, and mono
  /// for HE-AAC v2. That keeps speech up to 8 kHz, all that 16 kHz speech
  /// recognition uses. FFmpeg's own AAC decoder is not in the build, because
  /// the HE-AAC tools are under patent.
  ///
  /// A [maxDuration] stops the decode after that much audio, rounded up to a
  /// whole second, and sets [PcmAudio.truncated]. Corrupt packets are skipped.
  ///
  /// Throws [FfmpegException] with status -8 when the bytes are not audio, -5
  /// for audio this build cannot decode (such as xHE-AAC, AMR or AC-3), and -3
  /// when no audio decodes.
  static Future<PcmAudio> decodeAudio(
    Uint8List bytes, {
    int sampleRate = 16000,
    int channels = 1,
    Duration? maxDuration,
  }) async {
    _validateEncodedBytes(bytes);
    _validateAudioFormat(sampleRate, channels);
    var maxSeconds = 0;
    if (maxDuration != null) {
      if (maxDuration <= Duration.zero) {
        throw ArgumentError.value(
          maxDuration,
          'maxDuration',
          'must be positive',
        );
      }
      maxSeconds = (maxDuration.inMicroseconds + 999999) ~/ 1000000;
      _validateUint32(maxSeconds, 'maxDuration');
    }
    final snapshot = platform.snapshotBytes(bytes);
    return (await _getBackend()).decodeAudio(
      snapshot,
      sampleRate: sampleRate,
      channels: channels,
      maxSeconds: maxSeconds,
    );
  }

  /// Opens the first audio stream of [bytes] to decode it in pieces with
  /// [AudioDecoder.read], so the PCM of long audio need not be in memory at
  /// once. The conversion and the errors are those of [decodeAudio].
  ///
  /// The decoder holds a copy of [bytes] until [AudioDecoder.release]. In a
  /// browser each worker holds at most one open streaming decoder. Further
  /// opens wait for a release when all [TelosnexFfmpegWeb.workerCount]
  /// slots are occupied. Other jobs can run between reads.
  static Future<AudioDecoder> openAudio(
    Uint8List bytes, {
    int sampleRate = 16000,
    int channels = 1,
  }) async {
    _validateEncodedBytes(bytes);
    _validateAudioFormat(sampleRate, channels);
    final snapshot = platform.snapshotBytes(bytes);
    final backend = await (await _getBackend()).openAudioDecoder(
      snapshot,
      sampleRate: sampleRate,
      channels: channels,
    );
    return AudioDecoder._(backend, sampleRate, channels);
  }

  /// Like [openAudio], but reads a regular file from disk on demand. Native
  /// only. Pass a resolved local [path], not a URL or a symbolic link.
  /// The decoder keeps the file open until [AudioDecoder.release].
  ///
  /// Throws [FfmpegException] with status -9 for a file I/O error.
  static Future<AudioDecoder> openAudioFile(
    String path, {
    int sampleRate = 16000,
    int channels = 1,
  }) async {
    if (path.isEmpty || path.contains('\x00')) {
      throw ArgumentError.value(path, 'path');
    }
    _validateAudioFormat(sampleRate, channels);
    if (!const bool.fromEnvironment('dart.library.ffi')) {
      throw UnsupportedError('File paths require a native platform');
    }
    await _getBackend();
    final decoder = await platform.openAudioFile(path, sampleRate, channels);
    return AudioDecoder._(decoder, sampleRate, channels);
  }

  /// Opens an MP3 file to read PCM from any position, for a player.
  ///
  /// The file stays compressed in memory. A read costs the same at any
  /// position and returns the same samples as a decode from the start, except
  /// near a corrupt part of the file.
  ///
  /// The PCM has the source's rate and channels unless [sampleRate] or
  /// [channels] is given. In a browser, the decoder runs in a Worker of its
  /// own and takes no slot of [TelosnexFfmpegWeb.workerCount].
  ///
  /// Throws [FfmpegException] with status -5 for audio that is not an MP3
  /// file.
  static Future<SeekableAudioDecoder> openSeekableAudio(
    Uint8List bytes, {
    int? sampleRate,
    int? channels,
  }) async {
    _validateEncodedBytes(bytes);
    _validateAudioFormat(sampleRate ?? 48000, channels ?? 2);
    final snapshot = platform.snapshotBytes(bytes);
    await _getBackend();
    return SeekableAudioDecoder._(
      await platform.openSeekableAudio(
        snapshot,
        sampleRate ?? 0,
        channels ?? 0,
      ),
    );
  }

  static void _validateAudioFormat(int sampleRate, int channels) {
    if (sampleRate < 8000 || sampleRate > 192000) {
      throw ArgumentError.value(
        sampleRate,
        'sampleRate',
        'must be from 8000 to 192000',
      );
    }
    if (channels != 1 && channels != 2) {
      throw ArgumentError.value(channels, 'channels', 'must be 1 or 2');
    }
  }

  static void _validatePngCompression(int compressionLevel) {
    if (compressionLevel < 0 || compressionLevel > 9) {
      throw ArgumentError.value(
        compressionLevel,
        'compressionLevel',
        'must be from 0 to 9',
      );
    }
  }

  static void _validateUint32(int value, String name) {
    if (value < 0 || value > 0xffffffff) {
      throw ArgumentError.value(value, name, 'must fit uint32');
    }
  }

  static void _validateEncodeImage(RgbaImage image) {
    if (image.width > 0xffffffff ||
        image.height > 0xffffffff ||
        image.stride > 0xffffffff ||
        image.bytes.length > 0xffffffff) {
      throw ArgumentError.value(image, 'image', 'geometry exceeds uint32');
    }
  }
}

/// An audio decoder from [TelosnexFfmpeg.openAudio] or
/// [TelosnexFfmpeg.openAudioFile] that returns the PCM in pieces.
///
/// Calls run one at a time, in the order they are made. Call [release] when
/// done; a decoder that is not released is released when it is garbage
/// collected.
final class AudioDecoder {
  AudioDecoder._(this._backend, this.sampleRate, this.channels)
    : codec = AudioCodec.fromWireValue(_backend.codec),
      duration = _backend.durationMs == 0
          ? null
          : Duration(milliseconds: _backend.durationMs) {
    _finalizer.attach(this, _backend, detach: this);
  }

  static final _finalizer = Finalizer<AudioDecoderBackend>(
    (backend) => backend.release(),
  );

  final AudioDecoderBackend _backend;
  Future<void> _last = Future.value();
  bool _released = false;
  bool _ended = false;

  /// The PCM rate of every piece.
  final int sampleRate;

  /// The PCM channels of every piece.
  final int channels;

  /// Codec of the source stream.
  final AudioCodec codec;

  /// The container's duration, if it has one. For some formats it is an
  /// estimate, such as MP3 without a Xing tag.
  final Duration? duration;

  /// The next [maxDuration] of PCM, or null after the end. Every piece is
  /// [maxDuration] long, rounded down to whole frames, except the last.
  /// [PcmAudio.truncated] is false.
  ///
  /// Throws [FfmpegException] with status -3 at the end when no audio
  /// decoded. After a failure, the decoder takes only [release].
  Future<PcmAudio?> read(Duration maxDuration) {
    if (_released) throw StateError('The audio decoder is released');
    final frames = maxDuration.inMicroseconds * sampleRate ~/ 1000000;
    if (frames < 1 || frames * channels * 2 > 0xffffffff) {
      throw ArgumentError.value(
        maxDuration,
        'maxDuration',
        'must be at least one frame and at most 4 GiB of PCM',
      );
    }
    return _serial(() async {
      if (_ended) return null;
      final audio = await _backend.read(frames);
      if (audio.bytes.isNotEmpty) return audio;
      _ended = true;
      return null;
    });
  }

  /// Frees the decoder after the calls that are running. Safe to call more
  /// than once.
  Future<void> release() {
    if (_released) return _last;
    _released = true;
    return _serial(() async {
      _finalizer.detach(this);
      _backend.release();
    });
  }

  Future<T> _serial<T>(Future<T> Function() call) {
    final result = _last.then((_) => call());
    _last = result.then((_) {}, onError: (_) {});
    return result;
  }
}

/// A decoder from [TelosnexFfmpeg.openSeekableAudio] that reads PCM from any
/// position.
///
/// Calls run one at a time, in the order they are made. Call [release] when
/// done.
final class SeekableAudioDecoder {
  SeekableAudioDecoder._(this._backend)
    : codec = AudioCodec.fromWireValue(_backend.codec),
      sampleRate = _backend.sampleRate,
      channels = _backend.channels,
      frames = _backend.frames {
    _finalizer.attach(this, _backend, detach: this);
  }

  static final _finalizer = Finalizer<SeekableAudioBackend>(
    (backend) => backend.release(),
  );

  final SeekableAudioBackend _backend;
  Future<void> _last = Future.value();
  bool _released = false;

  /// Codec of the source stream.
  final AudioCodec codec;

  /// The PCM rate.
  final int sampleRate;

  /// The PCM channels.
  final int channels;

  /// The exact length of the PCM, in frames (samples per channel).
  final int frames;

  Duration get duration =>
      Duration(microseconds: frames * 1000000 ~/ sampleRate);

  /// Reads [count] frames from [frame]: fewer only at the end.
  Future<PcmAudio> read(int frame, int count) {
    if (_released) throw StateError('The audio decoder is released');
    RangeError.checkValueInInterval(frame, 0, frames, 'frame');
    if (count < 1 || count * channels * 2 > 0xffffffff) {
      throw ArgumentError.value(count, 'count');
    }
    return _serial(() => _backend.read(frame, count));
  }

  /// Frees the decoder after the calls that are running. Safe to call more
  /// than once.
  Future<void> release() {
    if (_released) return _last;
    _released = true;
    return _serial(() async {
      _finalizer.detach(this);
      _backend.release();
    });
  }

  Future<T> _serial<T>(Future<T> Function() call) {
    final result = _last.then((_) => call());
    _last = result.then((_) {}, onError: (_) {});
    return result;
  }
}

/// One 20 ms frame of signed PCM16 little endian in, one raw Opus packet out.
final class OpusEncoder extends _OpusStream {
  OpusEncoder._(super._backend);

  /// [pcm] must contain 480 mono samples at 24 kHz (960 bytes).
  Future<Uint8List> encode(Uint8List pcm) async {
    if (pcm.length != 960) throw ArgumentError('Expected 960 bytes of PCM16');
    return _process(pcm);
  }
}

/// Decodes one stream of raw Opus packets to signed PCM16 little endian.
final class OpusDecoder extends _OpusStream {
  OpusDecoder._(super._backend);

  /// Decode one packet without RTP or container headers, up to 120 ms.
  Future<Uint8List> decode(Uint8List packet) async {
    if (packet.isEmpty || packet.length > 1500) {
      throw ArgumentError('Expected 1 to 1500 bytes of Opus');
    }
    return _process(packet);
  }

  /// Synthesize 20 ms of PCM for one missing 20 ms packet.
  Future<Uint8List> concealLoss() => _process(Uint8List(0));
}

abstract base class _OpusStream {
  _OpusStream(this._backend) {
    _finalizer.attach(this, _backend, detach: this);
  }
  static final _finalizer = Finalizer<OpusBackend>(
    (backend) => backend.release().ignore(),
  );
  final OpusBackend _backend;
  Future<void> _tail = Future.value();
  Future<void>? _release;

  Future<Uint8List> _process(Uint8List input) async {
    if (_release != null) throw StateError('Opus stream released');
    final copy = Uint8List.fromList(input);
    final pending = _tail.then((_) => _backend.process(copy));
    _tail = pending.then<void>((_) {}, onError: (Object _) {});
    return pending;
  }

  /// Drain pending operations and free the codec. Safe to call more than once.
  Future<void> release() => _release ??= _tail.then((_) {
    _finalizer.detach(this);
    return _backend.release();
  });
}
