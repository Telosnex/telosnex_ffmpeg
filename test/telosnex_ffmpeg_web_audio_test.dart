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

  test('maxDuration truncates', () async {
    final audio = await TelosnexFfmpeg.decodeAudio(
      await _fetchFixture('speech_mp3.mp3'),
      maxDuration: const Duration(seconds: 2),
    );
    expect(audio.truncated, isTrue);
    expect(audio.duration, const Duration(seconds: 2));
  });
}
