import 'dart:typed_data';

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';
import 'package:test/test.dart';

/// One transcode must match the same steps with the pixels in Dart.
void defineTranscodeCases() {
  final source = RgbaImage(
    width: 97,
    height: 61,
    stride: 97 * 4,
    bytes: Uint8List.fromList([
      for (var y = 0; y < 61; y++)
        for (var x = 0; x < 97; x++) ...[
          (x * 37 + y * 11) & 255,
          (x * 5 + y * 59) & 255,
          (x * y) & 255,
          // Opaque, transparent and translucent areas.
          x < 32 ? 255 : (x < 64 ? 0 : (x * 7 + y) & 255),
        ],
    ]),
  );

  RgbaImage flattened(int red, int green, int blue) {
    final bytes = Uint8List.fromList(source.bytes);
    for (var i = 0; i < bytes.length; i += 4) {
      final alpha = bytes[i + 3];
      for (final (channel, color) in [red, green, blue].indexed) {
        bytes[i + channel] =
            (bytes[i + channel] * alpha + color * (255 - alpha) + 127) ~/ 255;
      }
      bytes[i + 3] = 255;
    }
    return RgbaImage(
      width: source.width,
      height: source.height,
      stride: source.stride,
      bytes: bytes,
    );
  }

  test('transcode flattens, then scales with the filter', () async {
    final png = await TelosnexFfmpeg.encodePng(source);
    for (final filter in [ScaleFilter.bicubic, ScaleFilter.lanczos]) {
      final result = await TelosnexFfmpeg.transcodeImage(
        png,
        output: const ImageOutput.png(),
        maxWidth: 40,
        maxHeight: 26,
        exactSize: true,
        filter: filter,
        backgroundColor: 0x00ffffff,
      );
      final expected = await TelosnexFfmpeg.scaleImage(
        flattened(255, 255, 255),
        width: 40,
        height: 26,
        filter: filter,
      );
      final actual = await TelosnexFfmpeg.decodeImage(result.bytes);
      expect(actual.width, 40);
      expect(actual.height, 26);
      expect(actual.bytes, expected.bytes, reason: filter.name);
    }
  });

  test('a background prevents passthrough of an image with alpha', () async {
    final png = await TelosnexFfmpeg.encodePng(source);
    final result = await TelosnexFfmpeg.transcodeImage(
      png,
      output: const ImageOutput.png(),
      passthroughIfUnchanged: true,
      backgroundColor: 0xff204060,
    );
    final actual = await TelosnexFfmpeg.decodeImage(result.bytes);
    expect(actual.bytes, flattened(0x20, 0x40, 0x60).bytes);
  });

  test('the default keeps alpha', () async {
    final png = await TelosnexFfmpeg.encodePng(source);
    final result = await TelosnexFfmpeg.transcodeImage(
      png,
      output: const ImageOutput.png(),
    );
    final actual = await TelosnexFfmpeg.decodeImage(result.bytes);
    expect(actual.bytes, source.bytes);
  });
}
