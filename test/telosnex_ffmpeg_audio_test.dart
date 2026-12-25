import 'dart:io';
import 'dart:math' as math;
import 'dart:typed_data';

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';
import 'package:test/test.dart';

const _fixtures = 'test/fixtures/audio';

/// The `say` sentence of tool/update_audio_fixtures.dart.
const _speechSeconds = 5.85;

Uint8List _fixture(String name) => File('$_fixtures/$name').readAsBytesSync();

/// RMS of each 20 ms window of 16 kHz mono PCM.
List<double> _envelope(PcmAudio audio) {
  expect(audio.sampleRate, 16000);
  expect(audio.channels, 1);
  final samples = audio.bytes.buffer.asInt16List(
    audio.bytes.offsetInBytes,
    audio.bytes.lengthInBytes ~/ 2,
  );
  const window = 320;
  return [
    for (var start = 0; start + window <= samples.length; start += window)
      math.sqrt(
        [for (var i = start; i < start + window; i++) samples[i] * samples[i]]
                .fold<double>(0, (a, b) => a + b) /
            window,
      ),
  ];
}

/// The best normalized correlation of two envelopes within +-10 windows
/// (200 ms) of lag. Speech at the wrong speed or garbled audio scores low.
double _similarity(List<double> a, List<double> b) {
  var best = -1.0;
  for (var lag = -10; lag <= 10; lag++) {
    final pairs = <(double, double)>[
      for (var i = 0; i < a.length; i++)
        if (i + lag >= 0 && i + lag < b.length) (a[i], b[i + lag]),
    ];
    final meanA = pairs.fold<double>(0, (s, p) => s + p.$1) / pairs.length;
    final meanB = pairs.fold<double>(0, (s, p) => s + p.$2) / pairs.length;
    var covariance = 0.0, varianceA = 0.0, varianceB = 0.0;
    for (final (x, y) in pairs) {
      covariance += (x - meanA) * (y - meanB);
      varianceA += (x - meanA) * (x - meanA);
      varianceB += (y - meanB) * (y - meanB);
    }
    best = math.max(best, covariance / math.sqrt(varianceA * varianceB));
  }
  return best;
}

void main() {
  late List<double> reference;

  setUpAll(() async {
    reference = _envelope(
      await TelosnexFfmpeg.decodeAudio(_fixture('speech_pcm16_16k_mono.wav')),
    );
  });

  test('capabilities include audio', () async {
    expect((await TelosnexFfmpeg.capabilities).canDecodeAudio, isTrue);
  });

  final decodable = {
    'speech_pcm16_16k_mono.wav': AudioCodec.pcm,
    'speech_pcm24_16k.wav': AudioCodec.pcm,
    'speech_pcm16_22k.aiff': AudioCodec.pcm,
    'speech_ulaw_8k.wav': AudioCodec.pcm,
    'speech_aac_lc_stereo.m4a': AudioCodec.aac,
    'speech_aac_lc_mono.m4a': AudioCodec.aac,
    'speech_aac_lc.aac': AudioCodec.aac,
    'speech_he_aac.m4a': AudioCodec.aac,
    'speech_he_aac_explicit.m4a': AudioCodec.aac,
    'speech_he_aac_v2.m4a': AudioCodec.aac,
    'speech_alac_mono.m4a': AudioCodec.alac,
    'speech_flac_mono.flac': AudioCodec.flac,
    'speech_mp3.mp3': AudioCodec.mp3,
    'speech_opus.opus': AudioCodec.opus,
    'speech_opus.webm': AudioCodec.opus,
    'speech_opus.caf': AudioCodec.opus,
    'speech_vorbis.ogg': AudioCodec.vorbis,
  };
  for (final MapEntry(key: name, value: codec) in decodable.entries) {
    test('decodes $name to 16 kHz mono speech', () async {
      final audio = await TelosnexFfmpeg.decodeAudio(_fixture(name));
      expect(audio.codec, codec);
      expect(audio.truncated, isFalse);
      expect(audio.duration.inMicroseconds / 1e6, closeTo(_speechSeconds, 0.2));
      expect(_similarity(_envelope(audio), reference), greaterThan(0.9));
    });
  }

  test('HE-AAC decodes as its half-rate AAC-LC core', () async {
    final he = await TelosnexFfmpeg.decodeAudio(_fixture('speech_he_aac.m4a'));
    expect(he.sourceSampleRate, lessThanOrEqualTo(24000));
    expect(he.sourceChannels, 2);

    final v2 = await TelosnexFfmpeg.decodeAudio(
      _fixture('speech_he_aac_v2.m4a'),
    );
    expect(v2.sourceSampleRate, lessThanOrEqualTo(24000));
    // Parametric Stereo is an HE-AAC v2 tool, so only the mono core decodes.
    expect(v2.sourceChannels, 1);
  });

  test('refuses xHE-AAC without opening the decoder', () async {
    await expectLater(
      TelosnexFfmpeg.decodeAudio(_fixture('speech_xhe_aac_signaled.m4a')),
      throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -5)),
    );
  });

  test('an image or random bytes are not audio', () async {
    final png = File(
      'test/fixtures/image_formats/sources/test.png',
    ).readAsBytesSync();
    final random = Uint8List.fromList(
      List.generate(4096, (i) => math.Random(i).nextInt(256)),
    );
    for (final bytes in [png, random]) {
      await expectLater(
        TelosnexFfmpeg.decodeAudio(bytes),
        throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -8)),
      );
    }
  });

  test('maxDuration stops the decode and marks it truncated', () async {
    final audio = await TelosnexFfmpeg.decodeAudio(
      _fixture('speech_mp3.mp3'),
      maxDuration: const Duration(milliseconds: 1500),
    );
    expect(audio.truncated, isTrue);
    expect(audio.duration, const Duration(seconds: 2));
  });

  test('converts to another rate and to stereo', () async {
    final audio = await TelosnexFfmpeg.decodeAudio(
      _fixture('speech_aac_lc_mono.m4a'),
      sampleRate: 8000,
      channels: 2,
    );
    expect(audio.sampleRate, 8000);
    expect(audio.channels, 2);
    expect(audio.duration.inMicroseconds / 1e6, closeTo(_speechSeconds, 0.2));
  });

  test('a file cut short decodes up to the cut', () async {
    for (final name in [
      'speech_aac_lc_stereo.m4a',
      'speech_mp3.mp3',
      'speech_opus.opus',
    ]) {
      final bytes = _fixture(name);
      final audio = await TelosnexFfmpeg.decodeAudio(
        Uint8List.sublistView(bytes, 0, bytes.length ~/ 2),
      );
      expect(audio.duration.inMilliseconds, inInclusiveRange(1500, 4500));
    }
  });

  test('validates arguments', () {
    final bytes = _fixture('speech_mp3.mp3');
    expect(() => TelosnexFfmpeg.decodeAudio(Uint8List(0)), throwsArgumentError);
    expect(
      () => TelosnexFfmpeg.decodeAudio(bytes, sampleRate: 7999),
      throwsArgumentError,
    );
    expect(
      () => TelosnexFfmpeg.decodeAudio(bytes, channels: 3),
      throwsArgumentError,
    );
    expect(
      () => TelosnexFfmpeg.decodeAudio(bytes, maxDuration: Duration.zero),
      throwsArgumentError,
    );
  });

  group('openAudioFile', () {
    for (final name in decodable.keys) {
      test('file and memory give identical PCM for $name', () async {
        final expected = await TelosnexFfmpeg.decodeAudio(_fixture(name));
        final decoder = await TelosnexFfmpeg.openAudioFile('$_fixtures/$name');
        final bytes = BytesBuilder(copy: false);
        try {
          expect(decoder.codec, expected.codec);
          while (true) {
            final piece = await decoder.read(const Duration(seconds: 2));
            if (piece == null) break;
            bytes.add(piece.bytes);
          }
          expect(bytes.takeBytes(), expected.bytes);
        } finally {
          await decoder.release();
        }
      });
    }

    test('seeks past 4 GiB to the MP4 index with a Unicode path', () async {
      final temp = Directory.systemTemp.createTempSync('decoder');
      addTearDown(() => temp.deleteSync(recursive: true));
      final file = File('${temp.path}/réunion 录音.m4a');
      final input = _fixture('speech_aac_lc_stereo.m4a');
      final data = ByteData.sublistView(input);
      var pos = 0;
      while (pos + 8 <= input.length && data.getUint32(pos + 4) != 0x6d6f6f76) {
        final size = data.getUint32(pos);
        expect(size, greaterThanOrEqualTo(8));
        pos += size;
      }
      expect(pos, lessThan(input.length));
      // Replace moov with a same-size 'free' to keep sample offsets intact.
      // Put the real index after a second, sparse 'free' box at the end.
      final indexSize = data.getUint32(pos);
      final free = Uint8List.fromList(input);
      ByteData.sublistView(free).setUint32(pos + 4, 0x66726565);
      // Avoid allocating gigabytes on a non-sparse NTFS file.
      final hole = Platform.isWindows ? 65536 : 1 << 32;
      final box = ByteData(16)
        ..setUint32(0, 1)
        ..setUint32(4, 0x66726565)
        ..setUint64(8, hole);
      file.openSync(mode: FileMode.write)
        ..writeFromSync(free)
        ..writeFromSync(box.buffer.asUint8List())
        ..setPositionSync(input.length + hole)
        ..writeFromSync(input, pos, pos + indexSize)
        ..closeSync();
      final decoder = await TelosnexFfmpeg.openAudioFile(
        file.path,
        sampleRate: 8000,
        channels: 2,
      );
      try {
        final expected = await TelosnexFfmpeg.decodeAudio(
          input,
          sampleRate: 8000,
          channels: 2,
        );
        expect(
          (await decoder.read(const Duration(seconds: 8)))!.bytes,
          expected.bytes,
        );
      } finally {
        await decoder.release();
      }
    });

    test('a file truncated mid-read does not give a successful EOF', () async {
      final dir = Directory.systemTemp.createTempSync('decoder');
      addTearDown(() => dir.deleteSync(recursive: true));
      final file = File('${dir.path}/live.wav');
      // Longer than the probe and the AVIO buffer.
      const size = 8 * 1024 * 1024;
      final wav = ByteData(44)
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
      file.openSync(mode: FileMode.write)
        ..writeFromSync(wav.buffer.asUint8List())
        ..truncateSync(size + 44)
        ..closeSync();
      final decoder = await TelosnexFfmpeg.openAudioFile(file.path);
      try {
        file.writeAsBytesSync([]);
        await expectLater(
          decoder.read(const Duration(minutes: 5)),
          throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -9)),
        );
      } finally {
        await decoder.release();
        await decoder.release();
      }
    });

    test(
      'rejects invalid names, missing files and unsupported codecs',
      () async {
        for (final path in ['', '$_fixtures/speech_mp3.mp3\x00other']) {
          await expectLater(
            TelosnexFfmpeg.openAudioFile(path),
            throwsArgumentError,
          );
        }
        for (final path in ['$_fixtures/missing.wav', _fixtures]) {
          await expectLater(
            TelosnexFfmpeg.openAudioFile(path),
            throwsA(
              isA<FfmpegException>().having((e) => e.status, 'status', -9),
            ),
          );
        }
        await expectLater(
          TelosnexFfmpeg.openAudioFile(
            '$_fixtures/speech_xhe_aac_signaled.m4a',
          ),
          throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -5)),
        );
      },
    );
  });

  group('openAudio', () {
    /// Every piece of [name], [piece] long, joined.
    Future<Uint8List> inPieces(
      String name,
      Duration piece, {
      int sampleRate = 16000,
      int channels = 1,
    }) async {
      final decoder = await TelosnexFfmpeg.openAudio(
        _fixture(name),
        sampleRate: sampleRate,
        channels: channels,
      );
      final joined = BytesBuilder(copy: false);
      try {
        final frames = piece.inMicroseconds * sampleRate ~/ 1000000;
        // Reads run in order without waiting for each other.
        final reads = [for (var i = 0; i < 40; i++) decoder.read(piece)];
        var ended = false;
        for (final read in reads) {
          final audio = await read;
          if (audio == null) {
            ended = true;
            continue;
          }
          expect(ended, isFalse, reason: 'a piece after the end');
          expect(audio.frameCount, lessThanOrEqualTo(frames));
          expect(audio.sampleRate, sampleRate);
          expect(audio.channels, channels);
          expect(audio.truncated, isFalse);
          joined.add(audio.bytes);
        }
        expect(ended, isTrue);
        expect(await decoder.read(piece), isNull);
      } finally {
        await decoder.release();
      }
      return joined.takeBytes();
    }

    for (final name in [
      'speech_mp3.mp3',
      'speech_aac_lc_stereo.m4a',
      'speech_he_aac_v2.m4a',
      'speech_opus.opus',
      'speech_vorbis.ogg',
      'speech_flac_mono.flac',
      'speech_pcm16_22k.aiff',
    ]) {
      test('the pieces of $name are the PCM of decodeAudio', () async {
        final whole = await TelosnexFfmpeg.decodeAudio(_fixture(name));
        expect(
          await inPieces(name, const Duration(milliseconds: 370)),
          whole.bytes,
        );
      });
    }

    test('stereo at 8 kHz, in pieces longer than the audio', () async {
      const name = 'speech_aac_lc_mono.m4a';
      final whole = await TelosnexFfmpeg.decodeAudio(
        _fixture(name),
        sampleRate: 8000,
        channels: 2,
      );
      expect(
        await inPieces(
          name,
          const Duration(seconds: 60),
          sampleRate: 8000,
          channels: 2,
        ),
        whole.bytes,
      );
    });

    test('reports the codec and the duration before decoding', () async {
      final decoder = await TelosnexFfmpeg.openAudio(
        _fixture('speech_aac_lc_stereo.m4a'),
      );
      expect(decoder.codec, AudioCodec.aac);
      expect(
        decoder.duration!.inMicroseconds / 1e6,
        closeTo(_speechSeconds, 0.2),
      );
      final first = (await decoder.read(const Duration(seconds: 1)))!;
      expect(first.sourceChannels, 2);
      expect(first.duration, const Duration(seconds: 1));
      await decoder.release();
      await decoder.release();
      expect(() => decoder.read(const Duration(seconds: 1)), throwsStateError);
    });

    test('refuses what decodeAudio refuses, at open', () async {
      await expectLater(
        TelosnexFfmpeg.openAudio(_fixture('speech_xhe_aac_signaled.m4a')),
        throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -5)),
      );
      await expectLater(
        TelosnexFfmpeg.openAudio(
          Uint8List.fromList(
            List.generate(4096, (i) => math.Random(i).nextInt(256)),
          ),
        ),
        throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -8)),
      );
    });

    test('validates arguments', () async {
      final bytes = _fixture('speech_mp3.mp3');
      expect(() => TelosnexFfmpeg.openAudio(Uint8List(0)), throwsArgumentError);
      expect(
        () => TelosnexFfmpeg.openAudio(bytes, channels: 3),
        throwsArgumentError,
      );
      final decoder = await TelosnexFfmpeg.openAudio(bytes);
      expect(() => decoder.read(Duration.zero), throwsArgumentError);
      await decoder.release();
    });
  });

  test('audio wire values are explicit', () {
    expect(AudioCodec.aac.wireValue, 1);
    expect(AudioCodec.pcm.wireValue, 7);
    expect(AudioCodec.fromWireValue(6), AudioCodec.alac);
    expect(AudioCodec.fromWireValue(99), AudioCodec.unknown);
  });

  group('openSeekableAudio', () {
    test('reads any part of an MP3 as a decode from the start does', () async {
      final decoder = await TelosnexFfmpeg.openSeekableAudio(
        _fixture('speech_mp3.mp3'),
      );
      addTearDown(decoder.release);
      expect(decoder.codec, AudioCodec.mp3);
      final frameBytes = decoder.channels * 2;
      final whole = (await decoder.read(0, decoder.frames)).bytes;
      expect(whole.length, decoder.frames * frameBytes);
      final random = math.Random(1);
      for (var i = 0; i < 20; i++) {
        final frame = random.nextInt(decoder.frames);
        final piece = (await decoder.read(frame, 4000)).bytes;
        final end = math.min(frame + 4000, decoder.frames);
        expect(
          piece,
          Uint8List.sublistView(whole, frame * frameBytes, end * frameBytes),
        );
      }
      expect((await decoder.read(decoder.frames, 1)).bytes, isEmpty);
    });

    test('refuses other formats and use after release', () async {
      await expectLater(
        TelosnexFfmpeg.openSeekableAudio(_fixture('speech_flac_mono.flac')),
        throwsA(isA<FfmpegException>().having((e) => e.status, 'status', -5)),
      );
      final decoder = await TelosnexFfmpeg.openSeekableAudio(
        _fixture('speech_mp3.mp3'),
      );
      await decoder.release();
      expect(() => decoder.read(0, 1), throwsStateError);
    });
  });
}
