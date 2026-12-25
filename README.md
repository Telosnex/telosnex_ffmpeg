# telosnex_ffmpeg

A cross-platform image codec and audio decoder built on a reduced, pinned
FFmpeg distribution behind one Dart API:

```text
                         src/telosnex_ffmpeg.h
                                │
              ┌─────────────────┴─────────────────┐
              │                                   │
      native code asset                    Emscripten module
         + dart:ffi                         + Web Worker
              │                                   │
              └────────── Future-based Dart API ──┘
```

Builds bundle SHA-256-pinned native and Web artifacts for Android, iOS, Linux,
macOS, Windows, and browsers. Each native artifact contains the stable shim
plus the official FFmpeg 9.1 release, decoder-only libaom 3.15.3, zlib 1.4,
and the AAC-LC decoder of Fedora's fdk-aac-free 2.0.3. FFmpeg 9.1 includes its native animated-WebP decoder and is pinned by the
release tag's exact peeled commit. Consumers do not install FFmpeg,
Homebrew, CocoaPods, or Gradle native dependencies. Browsers use the same
reduced codec profile through a bundled WebAssembly module running off the UI
thread in a module Worker.

## API

```dart
print(await TelosnexFfmpeg.capabilities);

final info = await TelosnexFfmpeg.probeImage(arbitraryBytes);

final image = await TelosnexFfmpeg.decodeImage(
  arbitraryBytes,
  maxWidth: 96,
  maxHeight: 96,
);
final paletteSource = await TelosnexFfmpeg.decodeImageBoxAverage(
  arbitraryBytes,
  maxDimension: 96,
  alphaMode: BoxAverageAlphaMode.opaqueOnly,
);
final jpeg = await TelosnexFfmpeg.encodeJpeg(
  image,
  quality: 90,
  chroma: JpegChroma.yuv444,
);
final png = await TelosnexFfmpeg.encodePng(image, compressionLevel: 9);

// Crop RGBA pixels and scale them to an exact size.
final scaled = await TelosnexFfmpeg.scaleImage(
  image,
  crop: const ImageCrop(x: 0, y: 40, width: 640, height: 960),
  width: 320,
  height: 480,
  filter: ScaleFilter.lanczos,
);

// Keep the decoded RGBA intermediate inside native/Wasm memory.
final thumbnail = await TelosnexFfmpeg.transcodeImage(
  arbitraryBytes,
  output: const ImageOutput.jpeg(
    quality: 80,
    chroma: JpegChroma.yuv420,
  ),
  maxWidth: 2048,
  maxHeight: 2048,
  applyOrientation: true,
  passthroughIfUnchanged: true,
);

// Decode, redact/mask, and encode without transferring full RGBA to Dart.
final redacted = await TelosnexFfmpeg.fillRectangle(
  screenshotBytes,
  rectangle: const ImageFillRect(
    x: 120,
    y: 80,
    width: 640,
    height: 480,
    color: 0xff777777,
  ),
  output: const ImageOutput.jpeg(quality: 100, chroma: JpegChroma.yuv444),
);

// Decode a recording to 16 kHz mono PCM16 for speech recognition.
final pcm = await TelosnexFfmpeg.decodeAudio(
  voiceMemoBytes,
  sampleRate: 16000,
  channels: 1,
  maxDuration: const Duration(hours: 4),
);
print('${pcm.codec} ${pcm.duration} ${pcm.bytes.length} bytes');
```

The API is asynchronous and lazily initialized on every platform. Native work
runs on helper isolates; browser work uses a bounded package-managed Worker/
Wasm pool for the page lifetime. Callers do not load or dispose codec handles.

## Why a shim instead of generated FFmpeg bindings?

`src/telosnex_ffmpeg.h` is a small, stable, fixed-width C ABI. It hides `AVFrame`,
`AVPacket`, allocator ownership, pixel-format negotiation, and FFmpeg version
differences. The same operation is exported natively and from Wasm:

```c
int32_t telosnex_ffmpeg_decode_image_rgba(
    const uint8_t *input,
    uint32_t input_length,
    uint32_t max_width,
    uint32_t max_height,
    telosnex_ffmpeg_image *output);
```

One coarse decode call performs format probing, first-frame decode, fit-within
scaling, RGBA conversion, and output allocation. JPEG and PNG encoding each use
one additional coarse call. `transcodeImage` fuses first-frame decode, EXIF
orientation, crop, fit-within scaling, and encode, so a potentially large RGBA
intermediate never crosses the FFI/Wasm boundary. That minimizes both calls and
memory traffic.

`scaleImage` takes RGBA pixels that are already in Dart, such as a
`dart:ui` snapshot, crops them, and scales the crop to an exact size with
FFmpeg's area, bilinear, bicubic, or Lanczos filter. The decode methods
always scale with the area filter.

`fillRectangle` fuses decode, an in-place solid RGBA fill, and JPEG/PNG encode.
It is intended for high-frequency screenshot masking where transferring a full
RGBA frame into Dart solely to overwrite a rectangle would dominate memory
traffic.

`decodeImageBoxAverage` instead decodes the full codec-native frame, feeds it
through one full-geometry color conversion in 64-row source slices, and
immediately assigns each completed RGBA row to fixed integer destination cells
with half-up rounding. POSIX native targets use sparse scratch storage and
discard completed physical pages, avoiding a resident full-resolution RGBA
intermediate while preserving byte-identical full-frame color conversion. Only
the small folded image crosses back from the native helper isolate or browser
Worker. Callers can average all RGBA samples or retain only fully opaque samples
for stable palette and theme-color extraction.

The image allow-list is JPEG, PNG/APNG, static and animated WebP, GIF, BMP,
TIFF, AVIF, PSD, and ICO; the reduced Wasm build includes the same codecs.
AVIF decoding uses a pinned, decoder-only libaom build and composes an
auxiliary alpha image into RGBA when present. PSD returns the flattened
composite image. ICO selects the largest embedded image (preferring higher bit
depth for ties) and applies classic BMP-backed icons' 1-bit AND transparency
mask. Other FFmpeg media inputs are rejected rather than silently treating a
video as an image. Unknown bytes return `FfmpegException` status `-6`;
recognized but unavailable formats and decode failures use distinct statuses.

RGBA8888 output can be encoded as JPEG or PNG. JPEG quality ranges from 1 to
100, supports either compact 4:2:0 or full-resolution 4:4:4 chroma, and
composites pixels onto a configurable `0xAARRGGBB` background because JPEG has
no alpha channel. PNG compression ranges from 0 to 9 and preserves alpha. Input
geometry is validated and capped at 100 million pixels.

`probeImage` returns coded and post-orientation display dimensions, image
format, EXIF orientation, advertised frame count, and an alpha hint without
materializing RGBA pixels. `transcodeImage` applies orientation before crop, so
crop coordinates match what a user sees. Scaling follows crop and never
upscales. Explicit `passthroughIfUnchanged` preserves an existing JPEG or PNG
when no transform is needed, avoiding generation loss and honoring the original
metadata and animation bytes.

`transcodeImage` scales with the area filter unless `filter` names another
one. `backgroundColor` composites the pixels onto an opaque color before
scaling, for a consumer that ignores alpha. `exactSize` scales to exactly
`maxWidth` by `maxHeight`.

Source images are capped at 100 million pixels and animated formats return
their first frame unless explicit unchanged passthrough preserves the original
file. Standalone `decodeImage` does not apply metadata orientation; fused
`transcodeImage` applies EXIF orientation from JPEG, PNG, WebP, and TIFF when
requested. AVIF grids and ICC color management are not currently applied.

## Audio

### Streaming Opus packets

For a voice session, use one encoder for the microphone and one decoder for
incoming audio. Each holds its state in a native helper isolate or a dedicated
browser Worker. Release them after the last packet. No file or RTP header is
added. For Ogg or WebM files use `decodeAudio` instead.

```dart
final encoder = await TelosnexFfmpeg.createOpusEncoder();
try {
  // One 20 ms frame: 480 signed little-endian mono samples at 24 kHz.
  final packet = await encoder.encode(pcm960Bytes);
  send(packet);
} finally {
  await encoder.release();
}

final decoder = await TelosnexFfmpeg.createOpusDecoder();
try {
  final pcm = await decoder.decode(receivedPacket);
  play(pcm);
} finally {
  await decoder.release();
}
```

The encoder targets 32 kbit/s, complexity 5. The decoder accepts up to
1,500 bytes per packet and returns 24 kHz mono PCM16 (up to 120 ms).
Use `decoder.concealLoss()` for a missing 20 ms packet. The caller handles
ordering, jitter and playback. Calls execute in submission order. Await each
operation to limit queue growth.

### Audio files

`decodeAudio` decodes the first audio stream of a file in memory and converts
it to interleaved signed 16-bit little-endian PCM at 8 to 192 kHz, mono or
stereo, with libswresample. It decodes:

| Codec | Containers |
|---|---|
| AAC-LC | MP4/M4A, ADTS (`.aac`), CAF, Matroska |
| MP3 | MP3, MP4 |
| Opus | Ogg, WebM/Matroska, CAF |
| Vorbis | Ogg, WebM/Matroska |
| FLAC | FLAC, Ogg, MP4 |
| ALAC | M4A, CAF |
| PCM, G.711 | WAV, W64, AIFF, CAF |

AAC decodes only with fdk-aac-free, through FFmpeg's `libfdk_aac` decoder.
FFmpeg's own AAC decoder is not in the build: it always includes the HE-AAC,
HE-AAC v2 and xHE-AAC tools, which are under patent. The build fails if any of
FFmpeg's AAC decoders is enabled. fdk-aac-free removes those tools, so
HE-AAC and HE-AAC v2 decode as their AAC-LC core: up to half the bandwidth,
and mono for HE-AAC v2. That keeps speech up to 8 kHz, which is all that
16 kHz speech recognition uses. `PcmAudio.sourceSampleRate` and
`sourceChannels` report what the decoder produced.

xHE-AAC returns `FfmpegException` status `-5`. The shim reads the
AudioSpecificConfig before FFmpeg opens a decoder and refuses every AAC
object type except AAC-LC, and HE-AAC or HE-AAC v2 over an AAC-LC core: the
fork keeps parts of its removed xHE-AAC code and crashes on such a stream.
AMR, AC-3 and other codecs that are not in the build also return `-5`. Bytes
that are not audio return `-8`.

Corrupt packets are skipped, and a file that is cut short decodes up to the
cut; the call fails with `-3` only if no audio decodes. `maxDuration` stops
the decode and sets `PcmAudio.truncated`. Output is limited to 4 GiB, about
37 hours of 16 kHz mono.

For long audio, `openAudio` decodes in pieces, so only one piece of PCM is in
memory. The pieces join to the output of `decodeAudio`:

```dart
final decoder = await TelosnexFfmpeg.openAudio(bytes);
try {
  print(decoder.duration); // The container's, before decoding.
  for (;;) {
    final piece = await decoder.read(const Duration(minutes: 10));
    if (piece == null) break;
    // Use piece.bytes.
  }
} finally {
  await decoder.release();
}
```

On native platforms, replace the first line with
`final decoder = await TelosnexFfmpeg.openAudioFile(path);` for a recording
on disk. Pass a resolved local path to a regular file. The caller gets any
permissions and keeps the file available until `release`. The decoder reads
and seeks on demand, including past 4 GiB. A file I/O error has status -9.

`openAudio(bytes)` holds a copy of the input until `release`. In a browser,
each worker can hold one streaming decoder. If all workers have a decoder,
the next `openAudio` waits for a release. Image jobs and one-shot audio
decodes can run between reads. Their working memory adds to the resident
decoder's memory. Release a decoder as soon as you finish reading.

## Browser platforms

Flutter web apps need no manual setup: the package declares its Worker,
JavaScript adapter, Emscripten module, and Wasm binary as package assets.
`flutter build web` places them under
`assets/packages/telosnex_ffmpeg/web/`, and the first `TelosnexFfmpeg` operation
resolves that path against the document base URI. This works with a non-root
Flutter `--base-href` as well as at `/`.

Plain Dart browser applications must serve the four sibling files from
`lib/web/` and configure their URL before the first operation:

```dart
TelosnexFfmpegWeb.workerUri = Uri.parse('/vendor/telosnex_ffmpeg/telosnex_ffmpeg_worker.mjs');
final info = await TelosnexFfmpeg.probeImage(bytes);
```

Keep all four files together because the module Worker imports the loader and
Emscripten module relatively, and the Emscripten module locates its Wasm binary
relatively. They must be served over HTTP(S) with JavaScript/Wasm MIME types;
`file://` does not provide a usable module-Worker origin.

The complete fixture conformance matrix is mirrored through the real
Worker/Wasm backend in Chrome dart2js, Chrome Dart2Wasm/WasmGC, and Safari
dart2js. It covers all 340 source fixtures, 21 deterministic operation recipes,
malformed inputs, metadata, scaling, and reviewed or independently generated
pixel references. Encoded inputs are
copied into transferable buffers before dispatch so transferring them never
detaches caller-owned Dart bytes. Encoded and RGBA results are transferred back
rather than structured-cloned.

## Native platforms

| Platform | Architectures | Minimum |
|---|---|---|
| Android | armv7, arm64, x64 | API 24 |
| iOS | arm64 device; arm64/x64 simulator | iOS 13 (arm64 simulator 14) |
| Linux | arm64, x64 | glibc 2.31 |
| macOS | arm64, x64 | macOS 12 |
| Windows | arm64, x64 | Windows 10 |

The build hook uses
[kiln](https://github.com/Telosnex/kiln). If the package
sources match `native_artifacts/prebuilt.json`, it downloads the library of
the target from the GitHub release named there, checks its SHA-256, and emits
it as a bundled Dart code asset. Otherwise it builds the library from source
with `tool/build_native_artifact.sh`. The user define `native_build` (`auto`,
`download` or `source`) changes this:

```yaml
hooks:
  user_defines:
    telosnex_ffmpeg:
      native_build: source
```

A source build needs CMake, git and the target compiler. Apple targets build
on macOS, Android targets on macOS or Linux, and Linux and Windows targets on
Linux (Windows with MinGW). A Windows host cannot build from source.

A package verifier locks the Worker, loader, Emscripten module, and Wasm
hashes. Unsupported tuples fail at build time rather than loading an
FFmpeg-free scaffold. Exact source commits, licenses, dependency-closure
checks, and reproduction commands are in
[`native_artifacts/README.md`](native_artifacts/README.md).

## Current pieces

- `hook/build.dart`: downloads and verifies the released library of the target,
  or builds it from source.
- `ffigen.yaml`: generates native `@Native` bindings from the stable header.
- `lib/src/backend/backend_native.dart`: validates ABI, copies memory safely,
  and runs decode on a helper isolate.
- `lib/src/backend/backend_web.dart`: Worker client selected with a conditional
  import, including request routing, error mapping, and transferable buffers.
- `lib/web/telosnex_ffmpeg_loader.mjs`: Emscripten linear-memory adapter for the
  same C ABI.
- `lib/web/telosnex_ffmpeg_worker.mjs`: request/response Worker protocol with
  transferable input and output buffers.
- `lib/web/telosnex_ffmpeg_module.{mjs,wasm}`: generated browser runtime. The
  release workflow builds it, `native_artifacts/web.json` pins it, and in a
  Flutter web build the package hook installs the four web files in
  `web/kiln/telosnex_ffmpeg/` of the app (kiln ADR 002).
- `tool/kiln/build_web.dart`: builds libaom, FFmpeg, and the C shim to Wasm with
  Emscripten 5.0.0.
- `tool/verify_artifacts.dart`: verifies exact source/profile pins.
  `dart run kiln:check` verifies the released native libraries and
  web files.
- `.github/workflows/kiln_release.yml`: builds all 12 native targets with the
  hook and publishes them as a GitHub release.
- `tool/support/abi_boundary_test.c`: positive ownership checks, WAV and
  AAC-LC audio checks, pieces of the audio decoder against the one-call
  decode, and 7,168 deterministic malformed
  descriptor/option/encoded-input cases.
- `tool/fdk_aac/CMakeLists.txt`: builds the static fdk-aac-free library from
  the source list of its `Makefile.am`.
- `tool/update_audio_fixtures.dart`: regenerates `test/fixtures/audio` on
  macOS.
- `tool/fetch_ffmpeg.sh`, `tool/fetch_fdk_aac.sh`: fetch the pinned upstream
  sources.
- `native_test/`: linked-FFmpeg format conformance suite with viewable PNG
  goldens and actual/expected/amplified-diff artifacts on failures.

## Development

```bash
dart pub get
dart run ffigen --config ffigen.yaml
tool/test_all.sh
```

The authoritative gate includes analysis, source/artifact verification, native
and browser fixture suites, deterministic operation recipes, macOS library
execution, and ASan/UBSan. Set `TELOSNEX_FFMPEG_FULL_RUNTIME_MATRIX=1` to
additionally execute the iOS, Android, Linux, and Windows libraries. The
runtime scripts test `build/native_artifacts/<target>/`: a local build, or
else the released file that `dart run tool/prebuilt_artifacts.dart <target>`
downloads.

Reproduce a generated operation failure as source/actual/expected/diff images:

```bash
dart run tool/render_synthetic_operation.dart --list
dart run tool/render_synthetic_operation.dart v1/crop-bottom-right /tmp/case
```

Safari tests need `package:test` 1.33 or newer, which drives Safari through
`safaridriver`. Enable it once: `sudo safaridriver --enable`.

Browsers cannot enumerate the fixture filesystem, so the corpus tests register
cases from `test/support/image_corpus_manifest.dart`. Refreshing the upstream
corpus regenerates it automatically. CI verifies it independently with:

```bash
dart run tool/update_browser_corpus_manifest.dart --check
```

Run the native format corpus against the library that the build hook gives
consumers:

```bash
cd native_test
dart pub get
dart test test/image_formats_golden_test.dart
dart test test/image_corpus_decode_test.dart
dart test test/image_corpus_reference_test.dart
dart test test/image_corpus_malformed_test.dart
```

Benchmark native FFmpeg on the 4000×5000 progressive-JPEG fixture:

```bash
cd benchmark
dart pub get
dart run bin/benchmark_wallpaper.dart [optional/input.jpg]
```

Build the reduced single-threaded FFmpeg WebAssembly libraries and module after
activating Emscripten:

```bash
dart run tool/kiln/build_web.dart --out /tmp/telosnex_ffmpeg_web
dart run kiln:web install-dev --from /tmp/telosnex_ffmpeg_web
node benchmark/benchmark_wallpaper_wasm.mjs [optional/input.jpg]
```

Without `--from`, `install-dev` downloads the released files of
`native_artifacts/web.json`. After a change to `lib/web/*.mjs`, run
`dart run kiln:web stamp`.

For a real browser run, link or copy the fixture to
`benchmark/wallpaper.jpg`, serve the package root, and open
`benchmark/benchmark_wallpaper_web.html` in Chrome. The final module is about
3.7 MiB with the pinned FFmpeg 9.1 release, libaom 3.15.3, libopus 1.6.1,
fdk-aac-free, the
nine image formats and the audio formats listed above, and JPEG/PNG encoders.

Build native libraries from immutable source commits into
`build/native_artifacts/<target>/`:

```bash
./tool/fetch_native_sources.sh
./tool/build_native_artifact.sh macos-arm64
./tool/build_native_linux_docker.sh linux-x64
./tool/build_native_windows_docker.sh windows-x64
./tool/build_native_windows_docker.sh windows-arm64
```

See `tool/build_native_artifact.sh` for the complete Apple and Android target
matrix. To publish a release, push to branch `kiln-release` (or
`kiln-release-dry` to build only), then merge the `kiln-manifest/<tag>`
branch that the workflow pushes.

## Next milestones

1. Add configurable resource limits, broader metadata support, and ICC color
   management.
2. Add a persistent native helper isolate and reusable decoder contexts to
   distinguish codec time from setup time in repeated workloads.
3. Generalize the build/ABI generator into a reusable dual-target C-library
   template.

See [doc/PORTING_C_LIBRARIES.md](doc/PORTING_C_LIBRARIES.md) for the reusable
pattern.
