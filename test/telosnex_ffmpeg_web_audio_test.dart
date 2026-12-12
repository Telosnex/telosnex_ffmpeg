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
    // The other Worker runs operations while the decoder holds one.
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

  test('maxDuration truncates', () async {
    final audio = await TelosnexFfmpeg.decodeAudio(
      await _fetchFixture('speech_mp3.mp3'),
      maxDuration: const Duration(seconds: 2),
    );
    expect(audio.truncated, isTrue);
    expect(audio.duration, const Duration(seconds: 2));
  });
}
