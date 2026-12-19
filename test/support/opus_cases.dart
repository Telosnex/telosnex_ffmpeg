import 'dart:math';
import 'dart:typed_data';

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';
import 'package:test/test.dart';

Uint8List _tone(int offset) {
  final samples = Int16List(480);
  for (var i = 0; i < samples.length; i++) {
    samples[i] = (12000 * sin(2 * pi * 440 * (offset + i) / 24000)).round();
  }
  return samples.buffer.asUint8List();
}

void opusCases() {
  late OpusEncoder encoder;
  late OpusDecoder decoder;
  setUp(() async {
    encoder = await TelosnexFfmpeg.createOpusEncoder();
    addTearDown(encoder.release);
    decoder = await TelosnexFfmpeg.createOpusDecoder();
    addTearDown(decoder.release);
  });
  test(
    '24 kHz mono round trip preserves pitch, packet order and input snapshots',
    () async {
      final pcm = Uint8List(960);
      final packets = <Future<Uint8List>>[];
      for (var i = 0; i < 30; i++) {
        pcm.setAll(0, _tone(i * 480));
        packets.add(encoder.encode(pcm));
      }
      pcm.fillRange(0, pcm.length, 0);
      final pending = Future.wait(packets);
      await encoder.release();
      final decoded = await Future.wait((await pending).map(decoder.decode));
      final samples = <int>[];
      for (final data in decoded.skip(5)) {
        expect(data.length, 960);
        samples.addAll(Int16List.view(data.buffer, data.offsetInBytes, 480));
      }
      var crossings = 0;
      for (var i = 1; i < samples.length; i++) {
        if (samples[i - 1] <= 0 && samples[i] > 0) crossings++;
      }
      expect(crossings, closeTo(220, 3));
      expect(samples.reduce(max), greaterThan(5000));
      await expectLater(encoder.encode(pcm), throwsStateError);
    },
  );
  test('raw Opus silence, variable duration, loss and release', () async {
    // RFC 6716 configuration 31, one or two equal-sized 20 ms frames.
    final silence = Uint8List.fromList([0xf8, 0xff, 0xfe]);
    final pair = Uint8List.fromList([0xf9, 0xff, 0xfe, 0xff, 0xfe]);
    expect(await decoder.decode(silence), hasLength(960));
    expect(await decoder.decode(pair), hasLength(1920));
    expect(await decoder.concealLoss(), hasLength(960));
    final pending = decoder.decode(silence);
    await Future.wait([decoder.release(), decoder.release()]);
    expect(await pending, hasLength(960));
    await expectLater(decoder.concealLoss(), throwsStateError);
  });
  test('rejects invalid inputs and still handles the next packet', () async {
    await expectLater(encoder.encode(Uint8List(959)), throwsArgumentError);
    await expectLater(decoder.decode(Uint8List(0)), throwsArgumentError);
    await expectLater(decoder.decode(Uint8List(1501)), throwsArgumentError);
    await expectLater(
      decoder.decode(Uint8List.fromList([3])),
      throwsA(isA<FfmpegException>()),
    );
    final input = Uint8List(972)..setAll(6, _tone(0));
    final packet = await encoder.encode(Uint8List.sublistView(input, 6, 966));
    expect(await decoder.decode(packet), hasLength(960));
    expect(input, hasLength(972));
  });
}
