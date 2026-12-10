/// Browser-only configuration for [TelosnexFfmpeg].
///
/// Native platforms ignore these settings entirely.
abstract final class TelosnexFfmpegWeb {
  /// Number of module Workers in the browser pool.
  ///
  /// Each Worker owns one Wasm runtime and runs one operation at a time. The
  /// valid range is 1 through 4. The backend reads this value once during its
  /// first initialization. Set it before the first [TelosnexFfmpeg] operation.
  static int workerCount = 2;

  /// Where to load `telosnex_ffmpeg_worker.mjs` from.
  ///
  /// When null, `kiln/telosnex_ffmpeg/telosnex_ffmpeg_worker.mjs` is
  /// resolved against the document base URI. In a Flutter web build, the
  /// telosnex_ffmpeg build hook installs the four web files there
  /// (kiln ADR 002).
  ///
  /// Non-Flutter embedders (for example `dart compile js` sites or browser
  /// tests) must serve this package's `lib/web/` directory somewhere
  /// same-origin and point this at the served `telosnex_ffmpeg_worker.mjs`. The
  /// worker imports `telosnex_ffmpeg_module.mjs` and `telosnex_ffmpeg_module.wasm`
  /// through `telosnex_ffmpeg_loader.mjs` relative to its own URL. All four web
  /// assets must stay siblings. The query `v=<webRuntimeVersion>` is added
  /// unless this URI has a `v` query. The Worker passes its query to all
  /// three sibling assets.
  /// Set this before the first [TelosnexFfmpeg] operation. The shared page-wide
  /// Worker pool keeps its original URL afterward.
  static Uri? workerUri;
}
