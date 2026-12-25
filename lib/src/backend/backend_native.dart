import 'dart:async';
import 'dart:ffi';
import 'dart:isolate';
import 'dart:typed_data';

import 'package:ffi/ffi.dart';

import '../../telosnex_ffmpeg_bindings_generated.dart' as native;
import '../models.dart';
import 'backend.dart';

Uint8List snapshotBytes(Uint8List bytes) => bytes;

Future<FfmpegBackend> loadBackend() async {
  final abiVersion = native.telosnex_ffmpeg_abi_version();
  if (abiVersion != native.TELOSNEX_FFMPEG_ABI_VERSION) {
    throw StateError(
      'telosnex_ffmpeg ABI mismatch: Dart expects '
      '${native.TELOSNEX_FFMPEG_ABI_VERSION}, native asset provides $abiVersion',
    );
  }

  final buildInfo = native
      .telosnex_ffmpeg_build_info()
      .cast<Utf8>()
      .toDartString();
  return _NativeBackend(
    FfmpegCapabilities(
      runtime: FfmpegRuntime.native,
      abiVersion: abiVersion,
      buildInfo: buildInfo,
      canDecodeImage: native.telosnex_ffmpeg_has_ffmpeg() != 0,
    ),
  );
}

final class _NativeBackend implements FfmpegBackend {
  const _NativeBackend(this.capabilities);

  @override
  final FfmpegCapabilities capabilities;

  @override
  Future<ImageInfo> probeImage(Uint8List encoded) =>
      Isolate.run(() => _probeImageOnHelperIsolate(encoded));

  @override
  Future<RgbaImage> decodeImage(
    Uint8List encoded, {
    required int maxWidth,
    required int maxHeight,
  }) => Isolate.run(
    () => _decodeImageOnHelperIsolate(encoded, maxWidth, maxHeight),
  );

  @override
  Future<RgbaImage> decodeImageBoxAverage(
    Uint8List encoded, {
    required int maxDimension,
    required BoxAverageAlphaMode alphaMode,
  }) => Isolate.run(
    () =>
        _decodeImageBoxAverageOnHelperIsolate(encoded, maxDimension, alphaMode),
  );

  @override
  Future<Uint8List> encodeJpeg(
    RgbaImage image, {
    required int quality,
    required JpegChroma chroma,
    required int backgroundColor,
  }) => Isolate.run(
    () => _encodeOnHelperIsolate(
      image,
      quality,
      _EncodedFormat.jpeg,
      chroma: chroma,
      backgroundColor: backgroundColor,
    ),
  );

  @override
  Future<Uint8List> encodePng(
    RgbaImage image, {
    required int compressionLevel,
  }) => Isolate.run(
    () => _encodeOnHelperIsolate(image, compressionLevel, _EncodedFormat.png),
  );

  @override
  Future<RgbaImage> scaleImage(
    RgbaImage image, {
    required ImageCrop? crop,
    required int width,
    required int height,
    required ScaleFilter filter,
  }) => Isolate.run(
    () => _scaleOnHelperIsolate(image, crop, width, height, filter),
  );

  @override
  Future<PcmAudio> decodeAudio(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
    required int maxSeconds,
  }) => Isolate.run(
    () =>
        _decodeAudioOnHelperIsolate(encoded, sampleRate, channels, maxSeconds),
  );

  @override
  Future<AudioDecoderBackend> openAudioDecoder(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
  }) async {
    // The decoder reads the input until it is released.
    final input = calloc<Uint8>(encoded.length);
    input.asTypedList(encoded.length).setAll(0, encoded);
    try {
      final opened = await Isolate.run(
        () => _openAudioDecoderOnHelperIsolate(
          input.address,
          encoded.length,
          sampleRate,
          channels,
        ),
      );
      return _NativeAudioDecoder(input, opened);
    } on Object {
      calloc.free(input);
      rethrow;
    }
  }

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
  }) => Isolate.run(
    () => _transcodeOnHelperIsolate(
      encoded,
      output,
      maxWidth,
      maxHeight,
      applyOrientation,
      crop,
      fill,
      passthroughIfUnchanged,
      filter,
      backgroundColor,
      exactSize,
    ),
  );
}

enum _EncodedFormat { jpeg, png }

Uint8List _encodeOnHelperIsolate(
  RgbaImage image,
  int option,
  _EncodedFormat format, {
  JpegChroma chroma = JpegChroma.yuv420,
  int backgroundColor = 0xffffffff,
}) {
  final input = calloc<Uint8>(image.bytes.length);
  final output = calloc<native.telosnex_ffmpeg_buffer>();
  try {
    input.asTypedList(image.bytes.length).setAll(0, image.bytes);
    final status = switch (format) {
      _EncodedFormat.jpeg => native.telosnex_ffmpeg_encode_jpeg_rgba(
        input,
        image.bytes.length,
        image.width,
        image.height,
        image.stride,
        option,
        chroma.wireValue,
        backgroundColor,
        output,
      ),
      _EncodedFormat.png => native.telosnex_ffmpeg_encode_png_rgba(
        input,
        image.bytes.length,
        image.width,
        image.height,
        image.stride,
        option,
        output,
      ),
    };
    if (status != 0) {
      final message = native
          .telosnex_ffmpeg_error_message(status)
          .cast<Utf8>()
          .toDartString();
      throw FfmpegException(status, message);
    }
    return Uint8List.fromList(output.ref.data.asTypedList(output.ref.length));
  } finally {
    native.telosnex_ffmpeg_buffer_release(output);
    calloc.free(output);
    calloc.free(input);
  }
}

RgbaImage _scaleOnHelperIsolate(
  RgbaImage image,
  ImageCrop? crop,
  int width,
  int height,
  ScaleFilter filter,
) {
  final input = calloc<Uint8>(image.bytes.length);
  final output = calloc<native.telosnex_ffmpeg_image>();
  try {
    input.asTypedList(image.bytes.length).setAll(0, image.bytes);
    final status = native.telosnex_ffmpeg_scale_rgba(
      input,
      image.bytes.length,
      image.width,
      image.height,
      image.stride,
      crop?.x ?? 0,
      crop?.y ?? 0,
      crop?.width ?? 0,
      crop?.height ?? 0,
      width,
      height,
      filter.wireValue,
      output,
    );
    _throwForStatus(status);
    return _copyRgbaImage(output.ref);
  } finally {
    native.telosnex_ffmpeg_image_release(output);
    calloc.free(output);
    calloc.free(input);
  }
}

ImageInfo _probeImageOnHelperIsolate(Uint8List encoded) {
  final input = calloc<Uint8>(encoded.length);
  final output = calloc<native.telosnex_ffmpeg_image_info>();
  try {
    input.asTypedList(encoded.length).setAll(0, encoded);
    final status = native.telosnex_ffmpeg_probe_image(
      input,
      encoded.length,
      output,
    );
    _throwForStatus(status);
    final info = output.ref;
    return ImageInfo(
      format: ImageFormat.fromWireValue(info.format),
      width: info.width,
      height: info.height,
      displayWidth: info.display_width,
      displayHeight: info.display_height,
      orientation: ImageOrientation.fromWireValue(info.orientation),
      frameCount: info.frame_count,
      hasAlpha: switch (info.has_alpha) {
        0 => false,
        1 => true,
        _ => null,
      },
    );
  } finally {
    calloc.free(output);
    calloc.free(input);
  }
}

EncodedImage _transcodeOnHelperIsolate(
  Uint8List encoded,
  ImageOutput outputSettings,
  int maxWidth,
  int maxHeight,
  bool applyOrientation,
  ImageCrop? crop,
  ImageFillRect? fill,
  bool passthroughIfUnchanged,
  ScaleFilter filter,
  int? backgroundColor,
  bool exactSize,
) {
  final input = calloc<Uint8>(encoded.length);
  final options = calloc<native.telosnex_ffmpeg_transcode_options>();
  final output = calloc<native.telosnex_ffmpeg_encoded_image>();
  try {
    input.asTypedList(encoded.length).setAll(0, encoded);
    final settings = options.ref;
    settings
      ..output_format = outputSettings.format.wireValue
      ..max_width = maxWidth
      ..max_height = maxHeight
      ..apply_orientation = applyOrientation ? 1 : 0
      ..crop_x = crop?.x ?? 0
      ..crop_y = crop?.y ?? 0
      ..crop_width = crop?.width ?? 0
      ..crop_height = crop?.height ?? 0
      ..fill_x = fill?.x ?? 0
      ..fill_y = fill?.y ?? 0
      ..fill_width = fill?.width ?? 0
      ..fill_height = fill?.height ?? 0
      ..fill_argb = fill?.color ?? 0
      ..jpeg_quality = 80
      ..jpeg_chroma = JpegChroma.yuv420.wireValue
      ..jpeg_background_argb = 0xffffffff
      ..png_compression_level = 6
      ..passthrough_if_unchanged = passthroughIfUnchanged ? 1 : 0
      ..scale_filter = filter.wireValue
      ..flatten = backgroundColor == null ? 0 : 1
      ..background_argb = backgroundColor ?? 0
      ..exact_size = exactSize ? 1 : 0;
    switch (outputSettings) {
      case JpegImageOutput():
        settings
          ..jpeg_quality = outputSettings.quality
          ..jpeg_chroma = outputSettings.chroma.wireValue
          ..jpeg_background_argb = outputSettings.backgroundColor;
      case PngImageOutput():
        settings.png_compression_level = outputSettings.compressionLevel;
    }
    final status = native.telosnex_ffmpeg_transcode_image(
      input,
      encoded.length,
      options,
      output,
    );
    _throwForStatus(status);
    final result = output.ref;
    return EncodedImage(
      bytes: Uint8List.fromList(result.data.asTypedList(result.length)),
      width: result.width,
      height: result.height,
      format: ImageFormat.fromWireValue(result.format),
    );
  } finally {
    native.telosnex_ffmpeg_encoded_image_release(output);
    calloc.free(output);
    calloc.free(options);
    calloc.free(input);
  }
}

PcmAudio _decodeAudioOnHelperIsolate(
  Uint8List encoded,
  int sampleRate,
  int channels,
  int maxSeconds,
) {
  final input = calloc<Uint8>(encoded.length);
  final output = calloc<native.telosnex_ffmpeg_audio>();
  try {
    input.asTypedList(encoded.length).setAll(0, encoded);
    final status = native.telosnex_ffmpeg_decode_audio_pcm16(
      input,
      encoded.length,
      sampleRate,
      channels,
      maxSeconds,
      output,
    );
    _throwForStatus(status);
    final audio = output.ref;
    return PcmAudio(
      bytes: Uint8List.fromList(audio.data.asTypedList(audio.length)),
      sampleRate: audio.sample_rate,
      channels: audio.channels,
      codec: AudioCodec.fromWireValue(audio.codec),
      sourceSampleRate: audio.source_sample_rate,
      sourceChannels: audio.source_channels,
      truncated: audio.truncated != 0,
    );
  } finally {
    native.telosnex_ffmpeg_audio_release(output);
    calloc.free(output);
    calloc.free(input);
  }
}

void _throwForStatus(int status) {
  if (status == 0) return;
  final message = native
      .telosnex_ffmpeg_error_message(status)
      .cast<Utf8>()
      .toDartString();
  throw FfmpegException(status, message);
}

RgbaImage _decodeImageOnHelperIsolate(
  Uint8List encoded,
  int maxWidth,
  int maxHeight,
) {
  final input = calloc<Uint8>(encoded.length);
  final output = calloc<native.telosnex_ffmpeg_image>();
  try {
    input.asTypedList(encoded.length).setAll(0, encoded);
    final status = native.telosnex_ffmpeg_decode_image_rgba(
      input,
      encoded.length,
      maxWidth,
      maxHeight,
      output,
    );
    if (status != 0) {
      final message = native
          .telosnex_ffmpeg_error_message(status)
          .cast<Utf8>()
          .toDartString();
      throw FfmpegException(status, message);
    }

    return _copyRgbaImage(output.ref);
  } finally {
    native.telosnex_ffmpeg_image_release(output);
    calloc.free(output);
    calloc.free(input);
  }
}

RgbaImage _decodeImageBoxAverageOnHelperIsolate(
  Uint8List encoded,
  int maxDimension,
  BoxAverageAlphaMode alphaMode,
) {
  final input = calloc<Uint8>(encoded.length);
  final output = calloc<native.telosnex_ffmpeg_image>();
  try {
    input.asTypedList(encoded.length).setAll(0, encoded);
    final status = native.telosnex_ffmpeg_decode_image_rgba_box_average(
      input,
      encoded.length,
      maxDimension,
      alphaMode.wireValue,
      output,
    );
    _throwForStatus(status);
    return _copyRgbaImage(output.ref);
  } finally {
    native.telosnex_ffmpeg_image_release(output);
    calloc.free(output);
    calloc.free(input);
  }
}

RgbaImage _copyRgbaImage(native.telosnex_ffmpeg_image image) {
  if (image.pixel_format !=
      native
          .telosnex_ffmpeg_pixel_format
          .TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888
          .value) {
    throw FfmpegException(
      -5,
      'Native asset returned unsupported pixel format ${image.pixel_format}',
    );
  }
  return RgbaImage(
    width: image.width,
    height: image.height,
    stride: image.stride,
    // Copy before releasing memory owned by the C shim. A future zero-copy API
    // can wrap malloc memory with NativeFinalizer, but this safe path also
    // matches ownership when copying from Wasm linear memory.
    bytes: Uint8List.fromList(image.data.asTypedList(image.length)),
  );
}

Future<AudioDecoderBackend> openAudioFile(
  String path,
  int sampleRate,
  int channels,
) async {
  final opened = await Isolate.run(() {
    final name = path.toNativeUtf8();
    try {
      return _openAudioDecoderOnHelperIsolate(
        name.address,
        null,
        sampleRate,
        channels,
      );
    } finally {
      malloc.free(name);
    }
  });
  return _NativeAudioDecoder(nullptr, opened);
}

/// What [_openAudioDecoderOnHelperIsolate] returns.
final class _OpenedAudioDecoder {
  const _OpenedAudioDecoder(this.address, this.codec, this.durationMs);

  final int address;
  final int codec;
  final int durationMs;
}

_OpenedAudioDecoder _openAudioDecoderOnHelperIsolate(
  int input,
  int? inputLength,
  int sampleRate,
  int channels,
) {
  final decoder = calloc<Pointer<native.telosnex_ffmpeg_audio_decoder>>();
  final info = calloc<native.telosnex_ffmpeg_audio_stream_info>();
  try {
    _throwForStatus(
      inputLength == null
          ? native.telosnex_ffmpeg_audio_decoder_open_file(
              Pointer.fromAddress(input),
              sampleRate,
              channels,
              decoder,
              info,
            )
          : native.telosnex_ffmpeg_audio_decoder_open(
              Pointer.fromAddress(input),
              inputLength,
              sampleRate,
              channels,
              decoder,
              info,
            ),
    );
    return _OpenedAudioDecoder(
      decoder.value.address,
      info.ref.codec,
      info.ref.duration_ms,
    );
  } finally {
    calloc.free(info);
    calloc.free(decoder);
  }
}

Future<SeekableAudioBackend> openSeekableAudio(
  Uint8List encoded,
  int sampleRate,
  int channels,
) async {
  await loadBackend(); // checks the ABI version
  // The decoder reads the input until it is released.
  final input = calloc<Uint8>(encoded.length);
  input.asTypedList(encoded.length).setAll(0, encoded);
  final address = input.address;
  final length = encoded.length;
  try {
    final opened = await Isolate.run(
      () => _openSeekableOnHelperIsolate(address, length, sampleRate, channels),
    );
    return _NativeSeekableAudio(input, opened);
  } on Object {
    calloc.free(input);
    rethrow;
  }
}

typedef _OpenedSeekable = ({
  int decoder,
  int codec,
  int sampleRate,
  int channels,
  int frames,
});

_OpenedSeekable _openSeekableOnHelperIsolate(
  int input,
  int inputLength,
  int sampleRate,
  int channels,
) {
  final decoder = calloc<Pointer<native.telosnex_ffmpeg_audio_decoder>>();
  final info = calloc<native.telosnex_ffmpeg_seekable_info>();
  try {
    _throwForStatus(
      native.telosnex_ffmpeg_audio_decoder_open_seekable(
        Pointer.fromAddress(input),
        inputLength,
        sampleRate,
        channels,
        decoder,
        info,
      ),
    );
    return (
      decoder: decoder.value.address,
      codec: info.ref.codec,
      sampleRate: info.ref.sample_rate,
      channels: info.ref.channels,
      frames: info.ref.frames,
    );
  } finally {
    calloc.free(info);
    calloc.free(decoder);
  }
}

final class _NativeSeekableAudio implements SeekableAudioBackend {
  _NativeSeekableAudio(this._input, _OpenedSeekable opened)
    : _decoder = opened.decoder,
      codec = opened.codec,
      sampleRate = opened.sampleRate,
      channels = opened.channels,
      frames = opened.frames;

  final Pointer<Uint8> _input;
  final int _decoder;
  bool _released = false;

  @override
  final int codec;
  @override
  final int sampleRate;
  @override
  final int channels;
  @override
  final int frames;

  @override
  Future<PcmAudio> read(int frame, int maxFrames) {
    if (_released) throw StateError('The audio decoder is released');
    final decoder = _decoder;
    return Isolate.run(
      () => _readAudioOnHelperIsolate(decoder, maxFrames, seekTo: frame),
    );
  }

  @override
  void release() {
    if (_released) return;
    _released = true;
    native.telosnex_ffmpeg_audio_decoder_release(Pointer.fromAddress(_decoder));
    calloc.free(_input);
  }
}

PcmAudio _readAudioOnHelperIsolate(int decoder, int maxFrames, {int? seekTo}) {
  final output = calloc<native.telosnex_ffmpeg_audio>();
  try {
    if (seekTo != null) {
      _throwForStatus(
        native.telosnex_ffmpeg_audio_decoder_seek(
          Pointer.fromAddress(decoder),
          seekTo,
        ),
      );
    }
    _throwForStatus(
      native.telosnex_ffmpeg_audio_decoder_read(
        Pointer.fromAddress(decoder),
        maxFrames,
        output,
      ),
    );
    final audio = output.ref;
    return PcmAudio(
      bytes: audio.length == 0
          ? Uint8List(0)
          : Uint8List.fromList(audio.data.asTypedList(audio.length)),
      sampleRate: audio.sample_rate,
      channels: audio.channels,
      codec: AudioCodec.fromWireValue(audio.codec),
      sourceSampleRate: audio.source_sample_rate,
      sourceChannels: audio.source_channels,
      truncated: false,
    );
  } finally {
    native.telosnex_ffmpeg_audio_release(output);
    calloc.free(output);
  }
}

final class _NativeAudioDecoder implements AudioDecoderBackend {
  _NativeAudioDecoder(this._input, _OpenedAudioDecoder opened)
    : _decoder = opened.address,
      codec = opened.codec,
      durationMs = opened.durationMs;

  final Pointer<Uint8> _input;
  final int _decoder;
  bool _released = false;

  @override
  final int codec;

  @override
  final int durationMs;

  @override
  Future<PcmAudio> read(int maxFrames) {
    if (_released) throw StateError('The audio decoder is released');
    final decoder = _decoder;
    return Isolate.run(() => _readAudioOnHelperIsolate(decoder, maxFrames));
  }

  @override
  void release() {
    if (_released) return;
    _released = true;
    native.telosnex_ffmpeg_audio_decoder_release(Pointer.fromAddress(_decoder));
    if (_input != nullptr) calloc.free(_input);
  }
}

// Keep one helper alive for the stream. Spawning an isolate per 20 ms frame
// would add scheduling work and complicate ownership of the codec pointer.
Future<OpusBackend> openOpus({required bool encode}) async {
  final port = ReceivePort();
  final replies = StreamIterator<dynamic>(port);
  try {
    await Isolate.spawn<SendPort>(
      encode ? _encodeLoop : _decodeLoop,
      port.sendPort,
      onExit: port.sendPort,
      onError: port.sendPort,
    );
    if (await replies.moveNext() && replies.current is SendPort) {
      return _NativeOpus(port, replies, replies.current as SendPort);
    }
    throw StateError('Opus startup failed: ${replies.current}');
  } catch (_) {
    port.close();
    rethrow;
  }
}

void _encodeLoop(SendPort out) => _opusLoop(out, true);
void _decodeLoop(SendPort out) => _opusLoop(out, false);

Future<void> _opusLoop(SendPort out, bool encode) async {
  if (native.telosnex_ffmpeg_abi_version() !=
      native.TELOSNEX_FFMPEG_ABI_VERSION) {
    throw StateError('Opus native ABI mismatch');
  }
  final state = native.telosnex_ffmpeg_opus_open(encode ? 1 : 0);
  if (state == nullptr) throw StateError('Cannot allocate Opus codec');
  final requests = ReceivePort();
  final memory = calloc<Uint8>(1500 + 5760);
  final output = memory + 1500;
  try {
    out.send(requests.sendPort);
    await for (final message in requests) {
      if (message == null) break;
      final bytes = message as Uint8List;
      memory.asTypedList(bytes.length).setAll(0, bytes);
      final size = native.telosnex_ffmpeg_opus_process(
        state,
        memory,
        bytes.length,
        output,
        5760,
      );
      out.send(size < 0 ? size : Uint8List.fromList(output.asTypedList(size)));
    }
  } finally {
    requests.close();
    calloc.free(memory);
    native.telosnex_ffmpeg_opus_release(state.cast());
  }
}

final class _NativeOpus implements OpusBackend {
  _NativeOpus(this._port, this._replies, this._requests);
  final ReceivePort _port;
  final StreamIterator<dynamic> _replies;
  final SendPort _requests;

  @override
  Future<Uint8List> process(Uint8List input) async {
    _requests.send(input);
    if (await _replies.moveNext()) {
      final reply = _replies.current;
      if (reply is Uint8List) return reply;
      if (reply is int) throw FfmpegException(reply, 'Opus packet failed');
    }
    _port.close();
    throw StateError('Opus isolate stopped');
  }

  @override
  Future<void> release() async {
    _requests.send(null);
    try {
      await _replies.moveNext(); // onExit, after native cleanup
    } finally {
      _port.close();
      await _replies.cancel();
    }
  }
}
