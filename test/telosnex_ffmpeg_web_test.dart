@TestOn('browser')
library;

import 'dart:typed_data';

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';
import 'package:test/test.dart';

import 'support/browser_test_support.dart';

Future<Uint8List> _fetchFixture(String name) =>
    fetchTestAsset('fixtures/image_formats/sources/$name');

void main() {
  setUpAll(
    () => TelosnexFfmpegWeb.workerUri = servedWorkerUri.replace(
      queryParameters: {'v': 'web-test-build'},
    ),
  );
  tearDownAll(() => TelosnexFfmpegWeb.workerUri = null);

  test('loads the Wasm worker and reports capabilities', () async {
    final capabilities = await TelosnexFfmpeg.capabilities;
    expect(capabilities.runtime, FfmpegRuntime.webAssembly);
    expect(capabilities.abiVersion, 5);
    expect(capabilities.canDecodeImage, isTrue);
    expect(capabilities.canEncodeJpeg, isTrue);
    expect(capabilities.canEncodePng, isTrue);
    expect(capabilities.buildInfo, contains('Lavc63.24.100'));
  });

  test('probes and decodes the first animated WebP frame', () async {
    final bytes = await _fetchFixture('test_animated.webp');

    final info = await TelosnexFfmpeg.probeImage(bytes);
    expect(info.format, ImageFormat.webp);
    expect((info.width, info.height), (800, 800));
    expect(info.hasAlpha, isTrue);

    final image = await TelosnexFfmpeg.decodeImage(
      bytes,
      maxWidth: 96,
      maxHeight: 96,
    );
    expect((image.width, image.height), (96, 96));
    expect(image.bytes.length, 96 * 96 * 4);
  });

  test('decode does not clobber the caller-visible input bytes', () async {
    final bytes = await _fetchFixture('test.jpg');
    final before = Uint8List.fromList(bytes);
    await TelosnexFfmpeg.decodeImage(bytes, maxWidth: 32, maxHeight: 32);
    expect(bytes, before);
  });

  test('round-trips decode -> encodePng -> probe -> decode', () async {
    final jpeg = await _fetchFixture('test.jpg');

    final image = await TelosnexFfmpeg.decodeImage(
      jpeg,
      maxWidth: 64,
      maxHeight: 64,
    );
    final png = await TelosnexFfmpeg.encodePng(image, compressionLevel: 6);
    expect(png.sublist(0, 4), [0x89, 0x50, 0x4e, 0x47]);

    final info = await TelosnexFfmpeg.probeImage(png);
    expect(info.format, ImageFormat.png);
    expect((info.width, info.height), (image.width, image.height));

    final decoded = await TelosnexFfmpeg.decodeImage(png);
    expect((decoded.width, decoded.height), (image.width, image.height));
    expect(decoded.bytes, image.bytes);
  });

  test('crops and scales RGBA pixels', () async {
    // Left half red, right half blue.
    final bytes = Uint8List(64 * 64 * 4);
    for (var i = 0; i < 64 * 64; i++) {
      bytes.setAll(i * 4, i % 64 < 32 ? [255, 0, 0, 255] : [0, 0, 255, 255]);
    }
    final image = RgbaImage(width: 64, height: 64, stride: 256, bytes: bytes);
    for (final filter in ScaleFilter.values) {
      final scaled = await TelosnexFfmpeg.scaleImage(
        image,
        crop: const ImageCrop(x: 32, y: 0, width: 32, height: 64),
        width: 5,
        height: 9,
        filter: filter,
      );
      expect((scaled.width, scaled.height, scaled.stride), (5, 9, 20));
      for (var i = 0; i < scaled.bytes.length; i += 4) {
        expect(scaled.bytes.sublist(i, i + 4), [0, 0, 255, 255]);
      }
    }
  });

  test('encodes JPEG with quality and chroma options', () async {
    final source = await _fetchFixture('test.png');
    final image = await TelosnexFfmpeg.decodeImage(
      source,
      maxWidth: 64,
      maxHeight: 64,
    );

    final jpeg = await TelosnexFfmpeg.encodeJpeg(
      image,
      quality: 90,
      chroma: JpegChroma.yuv444,
    );
    expect(jpeg.sublist(0, 3), [0xff, 0xd8, 0xff]);
    final info = await TelosnexFfmpeg.probeImage(jpeg);
    expect(info.format, ImageFormat.jpeg);
    expect((info.width, info.height), (image.width, image.height));
  });

  test('decodes with deterministic integer box averaging', () async {
    final source = RgbaImage(
      width: 2,
      height: 1,
      stride: 8,
      bytes: Uint8List.fromList(const [255, 0, 0, 255, 0, 0, 255, 0]),
    );
    final png = await TelosnexFfmpeg.encodePng(source);

    final included = await TelosnexFfmpeg.decodeImageBoxAverage(
      png,
      maxDimension: 1,
    );
    expect(included.bytes, [128, 0, 128, 128]);

    final opaqueOnly = await TelosnexFfmpeg.decodeImageBoxAverage(
      png,
      maxDimension: 1,
      alphaMode: BoxAverageAlphaMode.opaqueOnly,
    );
    expect(opaqueOnly.bytes, [255, 0, 0, 255]);
  });

  test('fills a rectangle inside the Worker', () async {
    final source = RgbaImage(
      width: 4,
      height: 3,
      stride: 16,
      bytes: Uint8List.fromList([
        for (var pixel = 0; pixel < 12; pixel++) ...[240, 241, 242, 255],
      ]),
    );
    final png = await TelosnexFfmpeg.encodePng(source);
    final filled = await TelosnexFfmpeg.fillRectangle(
      png,
      rectangle: const ImageFillRect(
        x: 1,
        y: 1,
        width: 2,
        height: 1,
        color: 0xff123456,
      ),
      output: const ImageOutput.png(),
    );
    final decoded = await TelosnexFfmpeg.decodeImage(filled.bytes);
    expect(decoded.bytes.sublist(20, 28), [
      0x12,
      0x34,
      0x56,
      0xff,
      0x12,
      0x34,
      0x56,
      0xff,
    ]);
  });

  test('transcodes with orientation, scale, and format change', () async {
    final source = await _fetchFixture('test_animated.webp');

    final thumbnail = await TelosnexFfmpeg.transcodeImage(
      source,
      output: const ImageOutput.jpeg(quality: 80),
      maxWidth: 100,
      maxHeight: 100,
    );
    expect(thumbnail.format, ImageFormat.jpeg);
    expect((thumbnail.width, thumbnail.height), (100, 100));
    expect(thumbnail.bytes.sublist(0, 3), [0xff, 0xd8, 0xff]);
  });

  test('rejects unrecognized bytes with status -6', () async {
    final garbage = Uint8List.fromList(List.generate(64, (i) => i * 7 & 0xff));
    await expectLater(
      TelosnexFfmpeg.decodeImage(garbage),
      throwsA(
        isA<FfmpegException>().having((error) => error.status, 'status', -6),
      ),
    );
  });

  test('serves interleaved concurrent requests by id', () async {
    final webp = await _fetchFixture('test.webp');
    final jpeg = await _fetchFixture('test.jpg');

    final results = await Future.wait([
      TelosnexFfmpeg.decodeImage(webp, maxWidth: 40, maxHeight: 40),
      TelosnexFfmpeg.decodeImage(jpeg, maxWidth: 56, maxHeight: 56),
      TelosnexFfmpeg.probeImage(webp).then((info) => info),
    ]);
    expect(((results[0] as RgbaImage).width), 40);
    expect(((results[1] as RgbaImage).width), 56);
    expect((results[2] as ImageInfo).format, ImageFormat.webp);
  });

  test('capabilities are shared page-wide', () async {
    expect(
      identical(
        await TelosnexFfmpeg.capabilities,
        await TelosnexFfmpeg.capabilities,
      ),
      isTrue,
    );
  });
}
