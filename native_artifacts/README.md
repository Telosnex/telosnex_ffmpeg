# Native libraries

Each native target gets one self-contained shim library. Homebrew, CocoaPods,
Gradle native dependencies, and a system FFmpeg installation are not used at
consumer build time or runtime.

`prebuilt.json` pins the library of each target by SHA-256 and names the
GitHub release that holds it. The workflow
`.github/workflows/kiln_release.yml` writes it: it runs `hook/build.dart` in
mode source for every target, uploads the libraries, and records the runner
and toolchain of each target. The hook uses the release only when the package
sources match its source key (`dart run kiln:key`). Check the
release with `dart run kiln:check`.

## Source pins

- FFmpeg `74e4393595cf2b5857f0da925c4e0dd74ea306e5` (`n9.1`)
- libaom `b141d9c45db236335351c8a4b2a14b3ade27c937` (`v3.15.3`)
- zlib `99623ef7097352da7993ba614161fd6a311e046e` (`v1.4`)
- fdk-aac `9896ddc0d08bb3f764f01d5e372bec1c068ad8f5` (Fedora's fdk-aac-free
  2.0.3, branch `stripped5` of
  `https://gitlab.freedesktop.org/wtaymans/fdk-aac-stripped.git`)
- libopus `22244de5a79bd1d6d623c32e72bf1954b56235be` (`v1.6.1`)
- native/Web build profile `11`

The reduced profile contains only libavformat, libavcodec, libavutil,
libswscale and libswresample functionality needed by the image and audio
shim. It disables programs, networking, devices, filters, assembly, runtime
CPU detection, GPL and nonfree components. libaom is decoder-only for AVIF.
zlib supplies PNG compression. fdk-aac-free is the only AAC decoder; the build
fails if FFmpeg's own AAC decoders are enabled. Profile 11 adds libopus for raw packets. All four are statically
included. fdk-aac is C++, built without exceptions or RTTI, and needs no C++
runtime. Profile 10 adds the audio decoders, demuxers and parsers of
`tool/build_native_artifact.sh`. Profile 9 enables FFmpeg's native animated-WebP
demuxer/decoder and its required VP8 decoder from the official `n9.1` release.
Every build requires the exact peeled release commit above.

Libraries expose only the versioned `telosnex_ffmpeg_*` shim ABI. Upstream symbols
are hidden with an exported-symbol list, ELF version script, or Windows module
definition. Licenses and notices are in the package `NOTICES`, in the
Flutter multi-license format. Flutter reads `NOTICES` in place of `LICENSE`,
which has only the package's own license.

## Matrix

| Target | Minimum | Release build |
|---|---|---|
| Android armv7, arm64, x64 | API 24 | ubuntu-22.04, NDK 28.2.13676358 |
| iOS arm64 device | iOS 13 | macos-15, Xcode |
| iOS arm64, x64 simulator | iOS 13 (arm64: 14) | macos-15, Xcode |
| Linux arm64, x64 | glibc 2.31 | Debian 11 container, GCC 10 |
| macOS arm64, x64 | macOS 12 | macos-15, Xcode |
| Windows x64 | Windows 10 | Debian 11 container, MinGW-w64 GCC 10 |
| Windows arm64 | Windows 10 UCRT | Debian 12 container, llvm-mingw 20260922 |

`prebuilt.json` has the exact toolchain of each target. `web.json` pins the
browser runtime of the same release: the Wasm module that the web job builds
with `tool/kiln/build_web.dart` in the pinned `emscripten/emsdk:5.0.0` image, and
the hand-written worker and loader in `lib/web/` (kiln ADR 002).
`manifest.json` pins the source commits (`dart run tool/verify_artifacts.dart`).

Unsupported target tuples fail in the build hook rather than silently shipping
an ABI scaffold without FFmpeg.

## Reproduction

```bash
tool/fetch_native_sources.sh

# Apple and Android (on macOS):
tool/build_native_artifact.sh macos-arm64
tool/build_native_artifact.sh ios-arm64-iphoneos
tool/build_native_artifact.sh android-arm64

# The Debian 11 Linux and MinGW Windows builds of the release workflow:
tool/build_native_linux_docker.sh linux-x64
tool/build_native_linux_docker.sh linux-arm64
tool/build_native_windows_docker.sh windows-x64

# Debian 12 plus SHA-256-pinned llvm-mingw 20260922 (GCC has no Windows arm64):
tool/build_native_windows_docker.sh windows-arm64
```

The libraries go to `build/native_artifacts/<target>/`. The hook runs the same
script with paths outside the package.

The Windows arm64 DLL imports only system DLLs: KERNEL32, bcrypt, and the
Universal C Runtime API sets present on Windows 10 and later. Wine cannot run
it; verify it on a Windows arm64 host by building
`tool/support/abi_boundary_test.c` with the same llvm-mingw release against an
import library generated from `src/exports_windows.def`, running it beside the
DLL, then running `dart test` in the package and `native_test` with a
`windows_arm64` Dart SDK.

`tool/build_native_artifact.sh` lists every direct target. Fetching verifies
immutable source commits. Building verifies architecture, exported symbols and
runtime dependency closure before printing the SHA-256 of the library.

Because FFmpeg is statically included inside the final shim library, downstream
binary distributors must review LGPL requirements. The corresponding source
revisions and complete relink scripts are recorded above; retain them with any
distributed binary.
