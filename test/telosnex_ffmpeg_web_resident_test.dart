@TestOn('browser')
library;

import 'dart:typed_data';

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';
import 'package:test/test.dart';

const _kMiB = 1024 * 1024;

// Different, non-periodic PCM on each pass catches stale handles and seeks.
Uint8List _wav(int seed) {
  const size = 16 * _kMiB;
  final data = ByteData(44 + size)
    ..setUint32(0, 0x52494646)
    ..setUint32(4, size + 36, Endian.little)
    ..setUint32(8, 0x57415645)
    ..setUint32(12, 0x666d7420)
    ..setUint32(16, 16, Endian.little)
    ..setUint16(20, 1, Endian.little)
    ..setUint16(22, 1, Endian.little)
    ..setUint32(24, 16000, Endian.little)
    ..setUint32(28, 32000, Endian.little)
    ..setUint16(32, 2, Endian.little)
    ..setUint16(34, 16, Endian.little)
    ..setUint32(36, 0x64617461)
    ..setUint32(40, size, Endian.little);
  for (var i = 44; i < data.lengthInBytes; i += 4) {
    data.setUint32(i, i ^ seed, Endian.little);
  }
  return data.buffer.asUint8List();
}

void main() {
  setUpAll(() {
    TelosnexFfmpegWeb.workerCount = 1;
    TelosnexFfmpegWeb.workerUri = Uri.parse('support/memory_worker.mjs');
  });
  // Run each variant in a fresh browser (-n serial or -n interleaved)
  // for independent high-water marks. Wasm memory cannot shrink.
  for (final interleave in [false, true]) {
    final mode = interleave ? 'interleaved' : 'serial';
    test('$mode: one worker reuses memory and preserves every sample', () async {
      final pixels = Uint8List(4 * _kMiB)..fillRange(0, 4 * _kMiB, 255);
      final image = RgbaImage(
        width: 1024,
        height: 1024,
        stride: 4096,
        bytes: pixels,
      );
      final png = await TelosnexFfmpeg.encodePng(image);
      Future<int> capacity() async =>
          (await TelosnexFfmpeg.probeImage(png)).displayWidth;
      final sizes = [await capacity()];
      expect(sizes.first, greaterThan(0));
      Future<void> checkImage() async {
        final encoded = await TelosnexFfmpeg.encodePng(
          image,
        ).timeout(const Duration(seconds: 5));
        expect(encoded, png);
      }

      var checked = 0;
      for (var round = 0; round < 8; round++) {
        final input = _wav(round);
        final decoder = await TelosnexFfmpeg.openAudio(input);
        var jobs = 0;
        var offset = 44;
        try {
          while (true) {
            final piece = await decoder.read(const Duration(seconds: 60));
            if (piece == null) break;
            final bytes = piece.bytes;
            for (var i = 0; i < bytes.length; i++) {
              if (bytes[i] != input[offset + i]) {
                fail('PCM mismatch at ${offset + i} in round $round');
              }
            }
            offset += bytes.length;
            checked += bytes.length;
            jobs++;
            if (interleave) await checkImage();
          }
          expect(offset, input.length);
        } finally {
          await decoder.release();
        }
        if (!interleave) {
          for (var i = 0; i < jobs; i++) {
            await checkImage();
          }
        }
        sizes.add(await capacity());
      }
      print(
        '$mode: verified $checked PCM bytes; Wasm capacity before and after each round: $sizes',
      );
      expect(sizes.skip(3), everyElement(lessThanOrEqualTo(sizes[2] + _kMiB)));
    }, timeout: const Timeout(Duration(minutes: 3)));
  }
}
