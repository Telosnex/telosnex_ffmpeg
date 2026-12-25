import 'dart:async';
import 'dart:collection';
import 'dart:js_interop';
import 'dart:typed_data';

import '../models.dart';
import '../web_config.dart';
import '../web_runtime.g.dart';
import 'backend.dart';

export 'backend_stub.dart' show openAudioFile;

/// Must match `TELOSNEX_FFMPEG_ABI_VERSION` in `src/telosnex_ffmpeg.h` and
/// `ABI_VERSION` in `lib/web/telosnex_ffmpeg_loader.mjs`.
const _abiVersion = 8;

/// Must match `TELOSNEX_FFMPEG_PIXEL_FORMAT_RGBA8888` in `src/telosnex_ffmpeg.h`.
const _pixelFormatRgba8888 = 1;

/// Where the telosnex_ffmpeg build hook installs the worker in a Flutter web
/// app (kiln ADR 002 D1, D8).
const defaultWorkerUrl = 'kiln/telosnex_ffmpeg/telosnex_ffmpeg_worker.mjs';

/// [workerUri] resolved against [baseUri], with the query
/// `v=<webRuntimeVersion>` unless it has a `v` query already (ADR 002 D7).
/// The Worker passes the query on to every file that it loads.
Uri resolveWorkerUrl(String baseUri, Uri? workerUri) {
  final resolved = Uri.parse(
    baseUri,
  ).resolveUri(workerUri ?? Uri.parse(defaultWorkerUrl));
  if (resolved.queryParameters.containsKey('v')) return resolved;
  return resolved.replace(
    queryParameters: {...resolved.queryParameters, 'v': webRuntimeVersion},
  );
}

/// Takes the API's call-time snapshot in JavaScript memory.
///
/// This keeps transfer from detaching caller-owned dart2js or JS-backed Wasm
/// input. It also avoids copying JS-backed Wasm input into Wasm memory and
/// then back into JavaScript before transfer.
Uint8List snapshotBytes(Uint8List bytes) => bytes.toJS.slice().toDart;

Future<FfmpegBackend> loadBackend() async {
  final workerCount = TelosnexFfmpegWeb.workerCount;
  if (workerCount < 1 || workerCount > 4) {
    throw RangeError.range(workerCount, 1, 4, 'TelosnexFfmpegWeb.workerCount');
  }
  final workerUrl = resolveWorkerUrl(
    _documentBaseUri,
    TelosnexFfmpegWeb.workerUri,
  ).toString();
  final workers = <_WebWorkerBackend>[];
  try {
    for (var index = 0; index < workerCount; index++) {
      workers.add(_WebWorkerBackend(workerUrl));
    }
    final capabilities = await Future.wait(
      workers.map((worker) => worker.initialize()),
    );
    final expected = capabilities.first;
    for (final actual in capabilities) {
      if (actual.abiVersion != expected.abiVersion ||
          actual.canDecodeImage != expected.canDecodeImage ||
          actual.buildInfo != expected.buildInfo) {
        throw StateError(
          'telosnex_ffmpeg Workers returned different capabilities',
        );
      }
    }
    return _WebPoolBackend(workerUrl, expected, workers);
  } on Object {
    for (final worker in workers) {
      worker.terminate();
    }
    rethrow;
  }
}

/// A bounded pool of independent Wasm runtimes.
final class _WebPoolBackend implements FfmpegBackend {
  _WebPoolBackend(
    this._workerUrl,
    this._capabilities,
    List<_WebWorkerBackend> workers,
  ) : _workers = workers.toSet(),
      _idleWorkers = Queue.of(workers) {
    for (final worker in workers) {
      worker.onIdleFailure = _handleIdleFailure;
    }
  }

  final String _workerUrl;
  final FfmpegCapabilities _capabilities;
  final Set<_WebWorkerBackend> _workers;
  final Queue<_WebWorkerBackend> _idleWorkers;
  final Queue<_QueuedOperation<Object?>> _operations = Queue();
  int _replacementsInProgress = 0;
  FfmpegException? _terminalError;

  @override
  FfmpegCapabilities get capabilities => _capabilities;

  @override
  Future<ImageInfo> probeImage(Uint8List encoded) {
    return _enqueue((worker) => worker.probeImage(encoded));
  }

  @override
  Future<RgbaImage> decodeImage(
    Uint8List encoded, {
    required int maxWidth,
    required int maxHeight,
  }) {
    return _enqueue(
      (worker) =>
          worker.decodeImage(encoded, maxWidth: maxWidth, maxHeight: maxHeight),
    );
  }

  @override
  Future<PcmAudio> decodeAudio(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
    required int maxSeconds,
  }) {
    return _enqueue(
      (worker) => worker.decodeAudio(
        encoded,
        sampleRate: sampleRate,
        channels: channels,
        maxSeconds: maxSeconds,
      ),
    );
  }

  @override
  Future<RgbaImage> decodeImageBoxAverage(
    Uint8List encoded, {
    required int maxDimension,
    required BoxAverageAlphaMode alphaMode,
  }) {
    return _enqueue(
      (worker) => worker.decodeImageBoxAverage(
        encoded,
        maxDimension: maxDimension,
        alphaMode: alphaMode,
      ),
    );
  }

  @override
  Future<Uint8List> encodeJpeg(
    RgbaImage image, {
    required int quality,
    required JpegChroma chroma,
    required int backgroundColor,
  }) {
    return _enqueue(
      (worker) => worker.encodeJpeg(
        image,
        quality: quality,
        chroma: chroma,
        backgroundColor: backgroundColor,
      ),
    );
  }

  @override
  Future<Uint8List> encodePng(
    RgbaImage image, {
    required int compressionLevel,
  }) {
    return _enqueue(
      (worker) => worker.encodePng(image, compressionLevel: compressionLevel),
    );
  }

  @override
  Future<RgbaImage> scaleImage(
    RgbaImage image, {
    required ImageCrop? crop,
    required int width,
    required int height,
    required ScaleFilter filter,
  }) {
    return _enqueue(
      (worker) => worker.scaleImage(
        image,
        crop: crop,
        width: width,
        height: height,
        filter: filter,
      ),
    );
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
  }) {
    return _enqueue(
      (worker) => worker.transcodeImage(
        encoded,
        output: output,
        maxWidth: maxWidth,
        maxHeight: maxHeight,
        applyOrientation: applyOrientation,
        crop: crop,
        fill: fill,
        passthroughIfUnchanged: passthroughIfUnchanged,
        filter: filter,
        backgroundColor: backgroundColor,
        exactSize: exactSize,
      ),
    );
  }

  /// Keep one decoder per runtime. Only its operations occupy the worker.
  @override
  Future<AudioDecoderBackend> openAudioDecoder(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
  }) {
    return _enqueue((worker) async {
      final decoder = await worker.openAudioDecoder(
        encoded,
        sampleRate: sampleRate,
        channels: channels,
      );
      worker.hasDecoder = true;
      return _ResidentAudioDecoder(this, decoder as _WorkerAudioDecoder);
    }, opensDecoder: true);
  }

  Future<T> _enqueue<T>(
    Future<T> Function(_WebWorkerBackend worker) operation, {
    bool opensDecoder = false,
    _WebWorkerBackend? owner,
  }) {
    final terminalError = _terminalError;
    if (terminalError != null) return Future.error(terminalError);
    if (owner != null && !_workers.contains(owner)) {
      return Future.error(_kDecoderLost);
    }
    final queued = _QueuedOperation<T>(operation, opensDecoder, owner);
    _operations.add(queued as _QueuedOperation<Object?>);
    _pump();
    return queued.future;
  }

  void _pump() {
    // Oldest runnable job first. A waiting open must never block the
    // reads and releases that make a decoder slot available.
    while (_idleWorkers.isNotEmpty && _operations.isNotEmpty) {
      _QueuedOperation<Object?>? next;
      _WebWorkerBackend? selected;
      for (final job in _operations) {
        for (final worker in _idleWorkers) {
          if (job.owner != null && job.owner != worker) continue;
          if (job.opensDecoder && worker.hasDecoder) continue;
          next = job;
          selected = worker;
          break;
        }
        if (next != null) break;
      }
      if (next == null || selected == null) return;
      _operations.remove(next);
      _idleWorkers.remove(selected);
      unawaited(_dispatch(selected, next));
    }
  }

  Future<void> _dispatch(
    _WebWorkerBackend worker,
    _QueuedOperation<Object?> operation,
  ) async {
    try {
      operation.complete(await operation.run(worker));
      _idleWorkers.add(worker);
    } on _WorkerFailure catch (failure, stackTrace) {
      operation.completeError(failure.error, stackTrace);
      _removeFailedWorker(worker);
    } on Object catch (error, stackTrace) {
      operation.completeError(error, stackTrace);
      _idleWorkers.add(worker);
    }
    _pump();
  }

  void _handleIdleFailure(_WebWorkerBackend worker, FfmpegException error) {
    _removeFailedWorker(worker);
    _pump();
  }

  void _removeFailedWorker(_WebWorkerBackend worker) {
    if (!_workers.remove(worker)) return;
    _idleWorkers.remove(worker);
    worker.terminate();
    // Handles cannot migrate to the new runtime, even if it reuses the
    // same numeric pointer. Other queued jobs still have valid inputs.
    _operations.removeWhere((job) {
      if (job.owner != worker) return false;
      job.completeError(_kDecoderLost, StackTrace.current);
      return true;
    });
    unawaited(_replaceWorker());
  }

  Future<void> _replaceWorker() async {
    _replacementsInProgress++;
    _WebWorkerBackend? replacement;
    try {
      replacement = _WebWorkerBackend(_workerUrl);
      final capabilities = await replacement.initialize();
      if (capabilities.abiVersion != _capabilities.abiVersion ||
          capabilities.canDecodeImage != _capabilities.canDecodeImage ||
          capabilities.buildInfo != _capabilities.buildInfo) {
        throw StateError(
          'replacement telosnex_ffmpeg Worker returned different capabilities',
        );
      }
      replacement.onIdleFailure = _handleIdleFailure;
      _workers.add(replacement);
      _idleWorkers.add(replacement);
    } on Object catch (error) {
      replacement?.terminate();
      if (_workers.isEmpty && _replacementsInProgress == 1) {
        _terminalError = FfmpegException(
          -2,
          'telosnex_ffmpeg has no live Workers after replacement failed: $error',
        );
      }
    } finally {
      _replacementsInProgress--;
    }
    if (_workers.isEmpty && _replacementsInProgress == 0) {
      _terminalError ??= const FfmpegException(
        -2,
        'telosnex_ffmpeg has no live Workers',
      );
      _failQueued(_terminalError!);
    }
    _pump();
  }

  void _failQueued(FfmpegException error) {
    while (_operations.isNotEmpty) {
      _operations.removeFirst().completeError(error, StackTrace.current);
    }
  }
}

final class _QueuedOperation<T> {
  _QueuedOperation(this._operation, this.opensDecoder, this.owner);

  final bool opensDecoder;
  final _WebWorkerBackend? owner;

  final Future<T> Function(_WebWorkerBackend worker) _operation;
  final Completer<T> _completer = Completer<T>();

  Future<T> get future => _completer.future;

  Future<T> run(_WebWorkerBackend worker) => _operation(worker);

  void complete(Object? value) => _completer.complete(value as T);

  void completeError(Object error, StackTrace stackTrace) =>
      _completer.completeError(error, stackTrace);
}

final class _WorkerFailure implements Exception {
  const _WorkerFailure(this.error);

  final FfmpegException error;
}

/// One module Worker and one Wasm runtime.
final class _WebWorkerBackend implements FfmpegBackend {
  _WebWorkerBackend(this._workerUrl)
    : _worker = _Worker(_workerUrl, _WorkerOptions(type: 'module')) {
    _worker.onmessage = _handleMessage.toJS;
    _worker.onerror = _handleError.toJS;
  }

  final String _workerUrl;
  final _Worker _worker;
  final _pending = <int, Completer<JSObject>>{};
  int _nextRequestId = 0;
  bool _terminated = false;
  bool hasDecoder = false;
  late final FfmpegCapabilities _capabilities;
  void Function(_WebWorkerBackend worker, FfmpegException error)? onIdleFailure;

  Future<FfmpegCapabilities> initialize() async {
    try {
      final result = _CapabilitiesResult.wrap(
        await _request(
          (id) => _WorkerRequest(id: id, operation: 'capabilities'),
        ),
      );
      if (result.abiVersion != _abiVersion) {
        throw StateError(
          'telosnex_ffmpeg ABI mismatch: Dart expects $_abiVersion, Wasm module '
          'provides ${result.abiVersion}',
        );
      }
      return _capabilities = FfmpegCapabilities(
        runtime: FfmpegRuntime.webAssembly,
        abiVersion: result.abiVersion,
        buildInfo: result.buildInfo,
        canDecodeImage: result.hasFfmpeg,
      );
    } on _WorkerFailure catch (failure) {
      throw failure.error;
    }
  }

  @override
  FfmpegCapabilities get capabilities => _capabilities;

  @override
  Future<ImageInfo> probeImage(Uint8List encoded) async {
    final buffer = _transferableBuffer(encoded);
    final result = _ProbeResult.wrap(
      await _request(
        (id) =>
            _WorkerRequest(id: id, operation: 'probeImage', encoded: buffer),
        transfer: buffer,
      ),
    );
    return ImageInfo(
      format: ImageFormat.fromWireValue(result.format),
      width: result.width,
      height: result.height,
      displayWidth: result.displayWidth,
      displayHeight: result.displayHeight,
      orientation: ImageOrientation.fromWireValue(result.orientation),
      frameCount: result.frameCount,
      hasAlpha: switch (result.hasAlpha) {
        0 => false,
        1 => true,
        _ => null,
      },
    );
  }

  @override
  Future<RgbaImage> decodeImage(
    Uint8List encoded, {
    required int maxWidth,
    required int maxHeight,
  }) async {
    final buffer = _transferableBuffer(encoded);
    final result = _DecodeResult.wrap(
      await _request(
        (id) => _WorkerRequest(
          id: id,
          operation: 'decodeImage',
          encoded: buffer,
          maxWidth: maxWidth,
          maxHeight: maxHeight,
        ),
        transfer: buffer,
      ),
    );
    return _rgbaImageFromResult(result);
  }

  @override
  Future<PcmAudio> decodeAudio(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
    required int maxSeconds,
  }) async {
    final buffer = _transferableBuffer(encoded);
    final result = _AudioResult.wrap(
      await _request(
        (id) => _WorkerRequest(
          id: id,
          operation: 'decodeAudio',
          encoded: buffer,
          sampleRate: sampleRate,
          channels: channels,
          maxSeconds: maxSeconds,
        ),
        transfer: buffer,
      ),
    );
    return PcmAudio(
      bytes: result.bytes.toDart,
      sampleRate: result.sampleRate,
      channels: result.channels,
      codec: AudioCodec.fromWireValue(result.codec),
      sourceSampleRate: result.sourceSampleRate,
      sourceChannels: result.sourceChannels,
      truncated: result.truncated,
    );
  }

  @override
  Future<AudioDecoderBackend> openAudioDecoder(
    Uint8List encoded, {
    required int sampleRate,
    required int channels,
  }) async {
    final buffer = _transferableBuffer(encoded);
    final result = _OpenAudioResult.wrap(
      await _request(
        (id) => _WorkerRequest(
          id: id,
          operation: 'openAudio',
          encoded: buffer,
          sampleRate: sampleRate,
          channels: channels,
        ),
        transfer: buffer,
      ),
    );
    return _WorkerAudioDecoder._(
      this,
      result.handle,
      result.codec,
      result.durationMs,
    );
  }

  @override
  Future<RgbaImage> decodeImageBoxAverage(
    Uint8List encoded, {
    required int maxDimension,
    required BoxAverageAlphaMode alphaMode,
  }) async {
    final buffer = _transferableBuffer(encoded);
    final result = _DecodeResult.wrap(
      await _request(
        (id) => _WorkerRequest(
          id: id,
          operation: 'decodeImageBoxAverage',
          encoded: buffer,
          maxDimension: maxDimension,
          alphaMode: alphaMode.wireValue,
        ),
        transfer: buffer,
      ),
    );
    return _rgbaImageFromResult(result);
  }

  @override
  Future<Uint8List> encodeJpeg(
    RgbaImage image, {
    required int quality,
    required JpegChroma chroma,
    required int backgroundColor,
  }) async {
    final buffer = _transferableBuffer(image.bytes);
    final result = _EncodeResult.wrap(
      await _request(
        (id) => _WorkerRequest(
          id: id,
          operation: 'encodeJpeg',
          bytes: buffer,
          width: image.width,
          height: image.height,
          stride: image.stride,
          quality: quality,
          chroma: chroma.wireValue,
          backgroundColor: backgroundColor,
        ),
        transfer: buffer,
      ),
    );
    return result.bytes.toDart;
  }

  @override
  Future<Uint8List> encodePng(
    RgbaImage image, {
    required int compressionLevel,
  }) async {
    final buffer = _transferableBuffer(image.bytes);
    final result = _EncodeResult.wrap(
      await _request(
        (id) => _WorkerRequest(
          id: id,
          operation: 'encodePng',
          bytes: buffer,
          width: image.width,
          height: image.height,
          stride: image.stride,
          compressionLevel: compressionLevel,
        ),
        transfer: buffer,
      ),
    );
    return result.bytes.toDart;
  }

  @override
  Future<RgbaImage> scaleImage(
    RgbaImage image, {
    required ImageCrop? crop,
    required int width,
    required int height,
    required ScaleFilter filter,
  }) async {
    final buffer = _transferableBuffer(image.bytes);
    final result = _DecodeResult.wrap(
      await _request(
        (id) => _WorkerRequest(
          id: id,
          operation: 'scaleImage',
          bytes: buffer,
          width: image.width,
          height: image.height,
          stride: image.stride,
          cropX: crop?.x ?? 0,
          cropY: crop?.y ?? 0,
          cropWidth: crop?.width ?? 0,
          cropHeight: crop?.height ?? 0,
          outputWidth: width,
          outputHeight: height,
          filter: filter.wireValue,
        ),
        transfer: buffer,
      ),
    );
    return _rgbaImageFromResult(result);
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
  }) async {
    final buffer = _transferableBuffer(encoded);
    final result = _TranscodeResult.wrap(
      await _request(
        (id) => _WorkerRequest(
          id: id,
          operation: 'transcodeImage',
          encoded: buffer,
          options: _TranscodeOptions(
            outputFormat: output.format.wireValue,
            maxWidth: maxWidth,
            maxHeight: maxHeight,
            applyOrientation: applyOrientation,
            cropX: crop?.x ?? 0,
            cropY: crop?.y ?? 0,
            cropWidth: crop?.width ?? 0,
            cropHeight: crop?.height ?? 0,
            fillX: fill?.x ?? 0,
            fillY: fill?.y ?? 0,
            fillWidth: fill?.width ?? 0,
            fillHeight: fill?.height ?? 0,
            fillColor: fill?.color ?? 0,
            jpegQuality: switch (output) {
              JpegImageOutput() => output.quality,
              PngImageOutput() => 80,
            },
            jpegChroma: switch (output) {
              JpegImageOutput() => output.chroma.wireValue,
              PngImageOutput() => JpegChroma.yuv420.wireValue,
            },
            jpegBackgroundColor: switch (output) {
              JpegImageOutput() => output.backgroundColor,
              PngImageOutput() => 0xffffffff,
            },
            pngCompressionLevel: switch (output) {
              JpegImageOutput() => 6,
              PngImageOutput() => output.compressionLevel,
            },
            passthroughIfUnchanged: passthroughIfUnchanged,
            scaleFilter: filter.wireValue,
            flatten: backgroundColor != null,
            backgroundColor: backgroundColor ?? 0,
            exactSize: exactSize,
          ),
        ),
        transfer: buffer,
      ),
    );
    return EncodedImage(
      bytes: result.bytes.toDart,
      width: result.width,
      height: result.height,
      format: ImageFormat.fromWireValue(result.format),
    );
  }

  void terminate([FfmpegException? error]) {
    if (_terminated) return;
    _terminated = true;
    _worker.terminate();
    _failAllPending(
      _WorkerFailure(
        error ??
            const FfmpegException(
              -2,
              'telosnex_ffmpeg Worker terminated during initialization',
            ),
      ),
    );
  }

  Future<JSObject> _request(
    _WorkerRequest Function(int id) build, {
    JSArrayBuffer? transfer,
  }) {
    if (_terminated) {
      return Future.error(
        const _WorkerFailure(
          FfmpegException(-2, 'telosnex_ffmpeg Worker terminated unexpectedly'),
        ),
      );
    }
    if (_pending.isNotEmpty) {
      throw StateError('telosnex_ffmpeg Worker received concurrent operations');
    }
    final id = _nextRequestId++;
    final completer = Completer<JSObject>();
    _pending[id] = completer;
    try {
      _worker.postMessage(
        build(id),
        (transfer == null ? const <JSObject>[] : <JSObject>[transfer]).toJS,
      );
    } on Object catch (error, stackTrace) {
      _pending.remove(id);
      completer.completeError(
        _WorkerFailure(
          FfmpegException(
            -2,
            'telosnex_ffmpeg Worker postMessage failed: $error',
          ),
        ),
        stackTrace,
      );
    }
    return completer.future;
  }

  void _handleMessage(_MessageEvent event) {
    final response = _WorkerResponse.wrap(event.data);
    final completer = _pending.remove(response.id);
    if (completer == null) return;
    final error = response.error;
    if (error != null) {
      completer.completeError(
        FfmpegException(
          error.status ?? -1,
          error.message ?? 'Unknown telosnex_ffmpeg worker error',
        ),
      );
      return;
    }
    final result = response.result;
    if (result == null) {
      completer.completeError(
        const FfmpegException(-1, 'telosnex_ffmpeg worker returned no result'),
      );
      return;
    }
    completer.complete(result);
  }

  /// Fires when the worker script itself fails to load or throws at top
  /// level, for example when the assets are not bundled or served.
  void _handleError(_ErrorEvent event) {
    final detail = event.message;
    final error = FfmpegException(
      -2,
      'telosnex_ffmpeg worker failed to load from $_workerUrl'
      '${detail == null || detail.isEmpty ? '' : ': $detail'}. Flutter web '
      'apps bundle it automatically; other embedders must serve '
      'package:telosnex_ffmpeg/web/ and set TelosnexFfmpegWeb.workerUri.',
    );
    final wasIdle = _pending.isEmpty;
    terminate(error);
    if (wasIdle) onIdleFailure?.call(this, error);
  }

  void _failAllPending(Object error) {
    final pending = List.of(_pending.values);
    _pending.clear();
    for (final completer in pending) {
      completer.completeError(error);
    }
  }
}

/// Converts the pool-owned snapshot to a transferable buffer. Under dart2js,
/// transfer can detach this private snapshot. Under dart2wasm, `toJS` copies
/// the snapshot out of linear memory.
JSArrayBuffer _transferableBuffer(Uint8List bytes) => bytes.toJS.buffer;

extension _JSUint8ArrayToBuffer on JSUint8Array {
  external JSArrayBuffer get buffer;

  external JSUint8Array slice();
}

@JS('document.baseURI')
external String get _documentBaseUri;

extension type _WorkerOptions._(JSObject _) implements JSObject {
  external factory _WorkerOptions({String type});
}

@JS('Worker')
extension type _Worker._(JSObject _) implements JSObject {
  external _Worker(String scriptURL, _WorkerOptions options);
  external void postMessage(JSAny? message, JSArray<JSObject> transfer);
  external set onmessage(JSFunction value);
  external set onerror(JSFunction value);
  external void terminate();
}

extension type _MessageEvent._(JSObject _) implements JSObject {
  external JSObject get data;
}

extension type _ErrorEvent._(JSObject _) implements JSObject {
  external String? get message;
}

/// One request for `lib/web/telosnex_ffmpeg_worker.mjs`. Constructing this
/// object-literal type includes only the arguments that are passed, matching
/// the per-operation shapes the worker reads.
extension type _WorkerRequest._(JSObject _) implements JSObject {
  external factory _WorkerRequest({
    int id,
    String operation,
    JSArrayBuffer encoded,
    JSArrayBuffer bytes,
    int width,
    int height,
    int stride,
    int maxWidth,
    int maxHeight,
    int maxDimension,
    int alphaMode,
    int quality,
    int chroma,
    int backgroundColor,
    int compressionLevel,
    int cropX,
    int cropY,
    int cropWidth,
    int cropHeight,
    int outputWidth,
    int outputHeight,
    int filter,
    int sampleRate,
    int channels,
    int maxSeconds,
    int handle,
    int maxFrames,
    int frame,
    _TranscodeOptions options,
  });
}

extension type _TranscodeOptions._(JSObject _) implements JSObject {
  external factory _TranscodeOptions({
    int outputFormat,
    int maxWidth,
    int maxHeight,
    bool applyOrientation,
    int cropX,
    int cropY,
    int cropWidth,
    int cropHeight,
    int fillX,
    int fillY,
    int fillWidth,
    int fillHeight,
    int fillColor,
    int jpegQuality,
    int jpegChroma,
    int jpegBackgroundColor,
    int pngCompressionLevel,
    bool passthroughIfUnchanged,
    int scaleFilter,
    bool flatten,
    int backgroundColor,
    bool exactSize,
  });
}

extension type _WorkerResponse.wrap(JSObject _) implements JSObject {
  external int get id;
  external JSObject? get result;
  external _WorkerError? get error;
}

extension type _WorkerError._(JSObject _) implements JSObject {
  external int? get status;
  external String? get message;
}

extension type _CapabilitiesResult.wrap(JSObject _) implements JSObject {
  external int get abiVersion;
  external bool get hasFfmpeg;
  external String get buildInfo;
}

extension type _ProbeResult.wrap(JSObject _) implements JSObject {
  external int get format;
  external int get width;
  external int get height;
  external int get displayWidth;
  external int get displayHeight;
  external int get orientation;
  external int get frameCount;
  external int get hasAlpha;
}

extension type _DecodeResult.wrap(JSObject _) implements JSObject {
  external JSUint8Array get bytes;
  external int get width;
  external int get height;
  external int get stride;
  external int get pixelFormat;
}

extension type _AudioResult.wrap(JSObject _) implements JSObject {
  external JSUint8Array get bytes;
  external int get sampleRate;
  external int get channels;
  external int get codec;
  external int get sourceSampleRate;
  external int get sourceChannels;
  external bool get truncated;
}

extension type _OpenSeekableResult.wrap(JSObject _) implements JSObject {
  external int get handle;
  external int get codec;
  external int get sampleRate;
  external int get channels;
  external int get frames;
}

extension type _OpenAudioResult.wrap(JSObject _) implements JSObject {
  external int get handle;
  external int get codec;
  external int get durationMs;
}

/// A decoder in one Worker's Wasm runtime.
final class _WorkerAudioDecoder implements AudioDecoderBackend {
  _WorkerAudioDecoder._(
    this._worker,
    this._handle,
    this.codec,
    this.durationMs,
  );

  final _WebWorkerBackend _worker;
  final int _handle;
  bool _released = false;

  @override
  final int codec;

  @override
  final int durationMs;

  @override
  Future<PcmAudio> read(int maxFrames) async {
    if (_released) throw StateError('The audio decoder is released');
    final result = _AudioResult.wrap(
      await _worker._request(
        (id) => _WorkerRequest(
          id: id,
          operation: 'readAudio',
          handle: _handle,
          maxFrames: maxFrames,
        ),
      ),
    );
    return PcmAudio(
      bytes: result.bytes.toDart,
      sampleRate: result.sampleRate,
      channels: result.channels,
      codec: AudioCodec.fromWireValue(result.codec),
      sourceSampleRate: result.sourceSampleRate,
      sourceChannels: result.sourceChannels,
      truncated: false,
    );
  }

  @override
  void release() => releaseAndWait().ignore();

  Future<void> releaseAndWait() async {
    if (_released) return;
    _released = true;
    try {
      await _worker._request(
        (id) =>
            _WorkerRequest(id: id, operation: 'releaseAudio', handle: _handle),
      );
    } on Object {
      // Do not reuse a runtime if we cannot confirm that it freed the input.
      throw const _WorkerFailure(_kDecoderLost);
    }
  }
}

const _kDecoderLost = FfmpegException(-2, 'Audio decoder worker was lost');

final class _ResidentAudioDecoder implements AudioDecoderBackend {
  _ResidentAudioDecoder(this._pool, this._decoder);

  final _WebPoolBackend _pool;
  final _WorkerAudioDecoder _decoder;
  bool _released = false;

  @override
  int get codec => _decoder.codec;

  @override
  int get durationMs => _decoder.durationMs;

  @override
  Future<PcmAudio> read(int maxFrames) =>
      _pool._enqueue((_) => _decoder.read(maxFrames), owner: _decoder._worker);

  @override
  void release() {
    if (_released) return;
    _released = true;
    _pool._enqueue<void>((worker) async {
      await _decoder.releaseAndWait();
      worker.hasDecoder = false;
    }, owner: _decoder._worker).ignore();
  }
}

extension type _EncodeResult.wrap(JSObject _) implements JSObject {
  external JSUint8Array get bytes;
}

extension type _TranscodeResult.wrap(JSObject _) implements JSObject {
  external JSUint8Array get bytes;
  external int get width;
  external int get height;
  external int get format;
}

RgbaImage _rgbaImageFromResult(_DecodeResult result) {
  if (result.pixelFormat != _pixelFormatRgba8888) {
    throw FfmpegException(
      -5,
      'Wasm module returned unsupported pixel format ${result.pixelFormat}',
    );
  }
  return RgbaImage(
    width: result.width,
    height: result.height,
    stride: result.stride,
    bytes: result.bytes.toDart,
  );
}

// Dedicated workers keep 20 ms packets off the image/file job queue. Each
// owns one codec and its Wasm heap for the stream's lifetime.
Future<OpusBackend> openOpus({required bool encode}) async {
  final url = resolveWorkerUrl(_documentBaseUri, TelosnexFfmpegWeb.workerUri);
  final worker = _WebWorkerBackend(url.toString());
  try {
    await worker.initialize();
    await worker._request(
      (id) => _WorkerRequest(
        id: id,
        operation: encode ? 'opusEncoder' : 'opusDecoder',
      ),
    );
    return _WebOpus(worker);
  } catch (error) {
    worker.terminate();
    if (error is _WorkerFailure) throw error.error;
    rethrow;
  }
}

// A player keeps its decoder open as long as the clip. The players share one
// Worker outside the pool, so they take no decoder slot from other jobs. A
// new Worker compiles the Wasm module, so it stays for a while after the last
// decoder.
Future<SeekableAudioBackend> openSeekableAudio(
  Uint8List encoded,
  int sampleRate,
  int channels,
) => (_PlaybackWorker.current ??= _PlaybackWorker()).open(
  encoded,
  sampleRate,
  channels,
);

final class _PlaybackWorker {
  _PlaybackWorker()
    : _worker = _WebWorkerBackend(
        resolveWorkerUrl(
          _documentBaseUri,
          TelosnexFfmpegWeb.workerUri,
        ).toString(),
      ) {
    _worker.onIdleFailure = (_, _) => _retire();
    _last = _worker.initialize().then<void>((_) {});
    _last.ignore();
  }

  static _PlaybackWorker? current;
  static const _idleTime = Duration(seconds: 60);

  final _WebWorkerBackend _worker;
  // Fails when the Worker did not start. Later calls then fail too.
  late Future<void> _last;
  int _users = 0;
  Timer? _idle;

  /// Runs [call] after the calls before it. The Worker takes one at a time.
  Future<T> _run<T>(Future<T> Function(_WebWorkerBackend worker) call) async {
    final before = _last;
    final done = Completer<void>();
    _last = before.then((_) => done.future);
    _last.ignore();
    try {
      await before;
      return await call(_worker);
    } on _WorkerFailure catch (failure) {
      _retire();
      throw failure.error;
    } on Object {
      if (_worker._terminated) _retire();
      rethrow;
    } finally {
      done.complete();
    }
  }

  Future<SeekableAudioBackend> open(
    Uint8List encoded,
    int sampleRate,
    int channels,
  ) async {
    _users++;
    _idle?.cancel();
    try {
      final opened = await _run((worker) async {
        final buffer = _transferableBuffer(encoded);
        return _OpenSeekableResult.wrap(
          await worker._request(
            (id) => _WorkerRequest(
              id: id,
              operation: 'openSeekableAudio',
              encoded: buffer,
              sampleRate: sampleRate,
              channels: channels,
            ),
            transfer: buffer,
          ),
        );
      });
      return _WebSeekableAudio(this, opened);
    } on Object {
      _leave();
      rethrow;
    }
  }

  void close(int handle) {
    _run<void>(
      (worker) => worker._request(
        (id) =>
            _WorkerRequest(id: id, operation: 'releaseAudio', handle: handle),
      ),
    ).ignore();
    _leave();
  }

  void _leave() {
    if (--_users > 0) return;
    _idle = Timer(_idleTime, _retire);
  }

  /// The next open starts a new Worker. This also frees the Wasm memory, which
  /// never shrinks.
  void _retire() {
    _idle?.cancel();
    if (identical(current, this)) current = null;
    _worker.terminate(_kDecoderLost);
  }
}

final class _WebSeekableAudio implements SeekableAudioBackend {
  _WebSeekableAudio(this._owner, _OpenSeekableResult opened)
    : _handle = opened.handle,
      codec = opened.codec,
      sampleRate = opened.sampleRate,
      channels = opened.channels,
      frames = opened.frames;

  final _PlaybackWorker _owner;
  final int _handle;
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
  Future<PcmAudio> read(int frame, int maxFrames) =>
      _owner._run((worker) async {
        final result = _AudioResult.wrap(
          await worker._request(
            (id) => _WorkerRequest(
              id: id,
              operation: 'readAudio',
              handle: _handle,
              maxFrames: maxFrames,
              frame: frame,
            ),
          ),
        );
        return PcmAudio(
          bytes: result.bytes.toDart,
          sampleRate: result.sampleRate,
          channels: result.channels,
          codec: AudioCodec.fromWireValue(result.codec),
          sourceSampleRate: result.sourceSampleRate,
          sourceChannels: result.sourceChannels,
          truncated: false,
        );
      });

  @override
  void release() {
    if (_released) return;
    _released = true;
    _owner.close(_handle);
  }
}

final class _WebOpus implements OpusBackend {
  _WebOpus(this._worker);
  final _WebWorkerBackend _worker;

  @override
  Future<Uint8List> process(Uint8List input) async {
    final buffer = _transferableBuffer(input);
    try {
      final result = await _worker._request(
        (id) => _WorkerRequest(id: id, operation: 'opusPacket', bytes: buffer),
        transfer: buffer,
      );
      return _DecodeResult.wrap(result).bytes.toDart;
    } on _WorkerFailure catch (failure) {
      throw failure.error;
    }
  }

  @override
  Future<void> release() async => _worker.terminate();
}
