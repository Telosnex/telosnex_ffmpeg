@TestOn('browser')
library;

import 'dart:typed_data';

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';
import 'package:test/test.dart';

import 'support/browser_test_support.dart';

Future<Uint8List> _fetchFixture(String name) =>
    fetchTestAsset('fixtures/audio/$name');

void main() {
  setUpAll(
    () => TelosnexFfmpegWeb.workerUri = servedWorkerUri.replace(
      queryParameters: {'v': 'web-test-build'},
    ),
  );
  tearDownAll(() => TelosnexFfmpegWeb.workerUri = null);

  test('the Wasm runtime can decode audio', () async {
    expect((await TelosnexFfmpeg.capabilities).canDecodeAudio, isTrue);
  });

  final decodable = {
    'speech_aac_lc_stereo.m4a': AudioCodec.aac,
    'speech_he_aac_v2.m4a': AudioCodec.aac,
    'speech_mp3.mp3': AudioCodec.mp3,
    'speech_opus.opus': AudioCodec.opus,
    'speech_vorbis.ogg': AudioCodec.vorbis,
    'speech_flac_mono.flac': AudioCodec.flac,
  };
  for (final MapEntry(key: name, value: codec) in decodable.entries) {
    test('decodes $name to 16 kHz mono', () async {
      final audio = await TelosnexFfmpeg.decodeAudio(await _fetchFixture(name));
      expect(audio.codec, codec);
      expect(audio.sampleRate, 16000);
      expect(audio.channels, 1);
      expect(audio.duration.inMicroseconds / 1e6, closeTo(5.85, 0.2));
    });
  }

  test('refuses xHE-AAC', () async {
    await expectLater(
      TelosnexFfmpeg.decodeAudio(
        await _fetchFixture('speech_xhe_aac_signaled.m4a'),
      ),
      throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -5)),
    );
  });

  test('openAudio: the pieces are the PCM of decodeAudio', () async {
    final bytes = await _fetchFixture('speech_aac_lc_stereo.m4a');
    final whole = await TelosnexFfmpeg.decodeAudio(bytes);
    final decoder = await TelosnexFfmpeg.openAudio(bytes);
    expect(decoder.codec, AudioCodec.aac);
    expect(decoder.duration!.inMicroseconds / 1e6, closeTo(5.85, 0.2));
    // A one-shot decode can run between reads.
    final other = await TelosnexFfmpeg.decodeAudio(
      await _fetchFixture('speech_mp3.mp3'),
    );
    expect(other.codec, AudioCodec.mp3);
    final joined = BytesBuilder(copy: false);
    for (;;) {
      final audio = await decoder.read(const Duration(milliseconds: 370));
      if (audio == null) break;
      joined.add(audio.bytes);
    }
    await decoder.release();
    expect(joined.takeBytes(), whole.bytes);
    // Both Workers take operations again.
    await Future.wait([
      for (var i = 0; i < 2; i++) TelosnexFfmpeg.decodeAudio(bytes),
    ]);
  });

  test('openAudio refuses xHE-AAC, and the Worker returns', () async {
    for (var i = 0; i < 3; i++) {
      await expectLater(
        TelosnexFfmpeg.openAudio(
          await _fetchFixture('speech_xhe_aac_signaled.m4a'),
        ),
        throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -5)),
      );
    }
    final decoder = await TelosnexFfmpeg.openAudio(
      await _fetchFixture('speech_mp3.mp3'),
    );
    expect(await decoder.read(const Duration(seconds: 1)), isNotNull);
    await decoder.release();
  });

  test(
    'a queued third open does not block images or reads on either worker',
    () async {
      final aac = await _fetchFixture('speech_aac_lc_stereo.m4a');
      final mp3 = await _fetchFixture('speech_mp3.mp3');
      final expected = await Future.wait([
        TelosnexFfmpeg.decodeAudio(aac),
        TelosnexFfmpeg.decodeAudio(mp3),
      ]);
      final pair = await Future.wait([
        TelosnexFfmpeg.openAudio(aac),
        TelosnexFfmpeg.openAudio(mp3),
      ]);
      var admitted = false;
      final third = TelosnexFfmpeg.openAudio(mp3).then((decoder) {
        admitted = true;
        return decoder;
      });
      try {
        final image = RgbaImage(
          width: 1,
          height: 1,
          stride: 4,
          bytes: Uint8List(4),
        );
        final png = await TelosnexFfmpeg.encodePng(
          image,
        ).timeout(const Duration(seconds: 5));
        expect(admitted, isFalse);
        Future<void> drain(int i) async {
          final pcm = BytesBuilder(copy: false);
          while (true) {
            final read = pair[i].read(const Duration(milliseconds: 217));
            final probe = TelosnexFfmpeg.probeImage(png);
            final piece = await read;
            expect((await probe).width, 1);
            if (piece == null) break;
            pcm.add(piece.bytes);
          }
          expect(pcm.takeBytes(), expected[i].bytes);
        }

        await Future.wait([drain(0), drain(1)]);
        expect(admitted, isFalse);
      } finally {
        for (final decoder in pair) {
          await decoder.release();
        }
        await (await third).release();
      }
    },
  );

  test('maxDuration truncates', () async {
    final audio = await TelosnexFfmpeg.decodeAudio(
      await _fetchFixture('speech_mp3.mp3'),
      maxDuration: const Duration(seconds: 2),
    );
    expect(audio.truncated, isTrue);
    expect(audio.duration, const Duration(seconds: 2));
  });

  test('openSeekableAudio reads any part, with every pool slot held', () async {
    final bytes = await _fetchFixture('speech_mp3.mp3');
    final held = [
      for (var i = 0; i < TelosnexFfmpegWeb.workerCount; i++)
        await TelosnexFfmpeg.openAudio(bytes),
    ];
    final decoder = await TelosnexFfmpeg.openSeekableAudio(bytes);
    final frameBytes = decoder.channels * 2;
    final whole = (await decoder.read(0, decoder.frames)).bytes;
    expect(whole.length, decoder.frames * frameBytes);
    for (final frame in [100000, 7, 54321, decoder.frames - 100]) {
      final piece = (await decoder.read(frame, 100)).bytes;
      expect(
        piece,
        Uint8List.sublistView(
          whole,
          frame * frameBytes,
          (frame + 100) * frameBytes,
        ),
      );
    }
    await decoder.release();
    await expectLater(
      TelosnexFfmpeg.openSeekableAudio(
        await _fetchFixture('speech_flac_mono.flac'),
      ),
      throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -5)),
    );
    for (final decoder in held) {
      await decoder.release();
    }
  });

  test('seekable decoders share a Worker', () async {
    final bytes = await _fetchFixture('speech_mp3.mp3');
    final decoders = await Future.wait([
      for (var i = 0; i < 3; i++) TelosnexFfmpeg.openSeekableAudio(bytes),
    ]);
    final reference = (await decoders.first.read(5000, 2000)).bytes;
    final reads = await Future.wait([
      for (final decoder in decoders) decoder.read(5000, 2000),
    ]);
    for (final read in reads) {
      expect(read.bytes, reference);
    }
    // A refused file and a release leave the others open.
    await expectLater(
      TelosnexFfmpeg.openSeekableAudio(Uint8List.fromList([1, 2, 3, 4])),
      throwsA(isA<FfmpegException>()),
    );
    await decoders.first.release();
    expect((await decoders.last.read(5000, 2000)).bytes, reference);
    for (final decoder in decoders) {
      await decoder.release();
    }
    final again = await TelosnexFfmpeg.openSeekableAudio(bytes);
    expect((await again.read(5000, 2000)).bytes, reference);
    await again.release();
  });
}
