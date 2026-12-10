/// Regenerates test/fixtures/audio on macOS.
///
/// The speech is from `say`. Apple's `afconvert` encodes AAC-LC, HE-AAC,
/// HE-AAC v2, ALAC, FLAC, Opus in CAF, G.711 and PCM. It cannot write MP3,
/// Vorbis, or Opus in Ogg or WebM, so the tool builds two encoders in --work:
/// LAME 3.100 (SHA-256 checked) for MP3, and an `ffmpeg` program from the
/// pinned FFmpeg source in third_party/ffmpeg, with FFmpeg's native Opus and
/// Vorbis encoders. Neither is part of the package.
///
/// Two AAC fixtures rewrite the AudioSpecificConfig of the HE-AAC file:
/// explicit hierarchical HE-AAC (object type 5 over an AAC-LC core) and an
/// xHE-AAC signal (object type 42). No free encoder writes xHE-AAC; the
/// decoder must refuse it from the signal alone.
///
///     dart run tool/update_audio_fixtures.dart [--work <dir>]
library;

import 'dart:io';
import 'dart:typed_data';

import 'package:crypto/crypto.dart';

const _sentence =
    'The quick brown fox jumps over the lazy dog. '
    'Telosnex transcribes recorded audio on the device.';
const _lameUrl =
    'https://downloads.sourceforge.net/project/lame/lame/3.100/'
    'lame-3.100.tar.gz';
const _lameSha256 =
    'ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e';

Future<void> main(List<String> args) async {
  if (!Platform.isMacOS) _fail('This tool needs macOS: say and afconvert.');
  final root = Directory.fromUri(Platform.script.resolve('..')).absolute.path;
  final work = Directory(
    args.length == 2 && args[0] == '--work'
        ? args[1]
        : '${Directory.systemTemp.path}/telosnex_ffmpeg_audio_fixtures',
  )..createSync(recursive: true);
  final out = Directory('$root/test/fixtures/audio')
    ..createSync(recursive: true);
  final w = work.absolute.path;
  final o = out.path;

  await _run('say', ['-v', 'Samantha', '-o', '$w/speech.aiff', _sentence]);
  await _run('afconvert', [
    ...['-f', 'WAVE', '-d', 'LEI16@48000', '-c', '1'],
    '$w/speech.aiff',
    '$w/mono48.wav',
  ]);
  await _run('afconvert', [
    ...['-f', 'WAVE', '-d', 'LEI16@44100', '-c', '2'],
    '$w/speech.aiff',
    '$w/stereo44.wav',
  ]);

  Future<void> af(String source, String name, List<String> options) =>
      _run('afconvert', [...options, '$w/$source', '$o/$name']);
  await af('speech.aiff', 'speech_pcm16_16k_mono.wav', [
    ...['-f', 'WAVE', '-d', 'LEI16@16000', '-c', '1'],
  ]);
  await af('speech.aiff', 'speech_pcm16_22k.aiff', [
    ...['-f', 'AIFF', '-d', 'BEI16@22050', '-c', '1'],
  ]);
  await af('speech.aiff', 'speech_ulaw_8k.wav', [
    ...['-f', 'WAVE', '-d', 'ulaw@8000', '-c', '1'],
  ]);
  await af('stereo44.wav', 'speech_aac_lc_stereo.m4a', [
    ...['-f', 'm4af', '-d', 'aac', '-b', '64000'],
  ]);
  await af('speech.aiff', 'speech_aac_lc_mono.m4a', [
    ...['-f', 'm4af', '-d', 'aac@22050', '-c', '1', '-b', '32000'],
  ]);
  await af('stereo44.wav', 'speech_aac_lc.aac', [
    ...['-f', 'adts', '-d', 'aac', '-b', '48000'],
  ]);
  await af('stereo44.wav', 'speech_he_aac.m4a', [
    ...['-f', 'm4af', '-d', 'aach', '-b', '32000'],
  ]);
  await af('stereo44.wav', 'speech_he_aac_v2.m4a', [
    ...['-f', 'm4af', '-d', 'aacp', '-b', '24000'],
  ]);
  await af('speech.aiff', 'speech_alac_mono.m4a', [
    ...['-f', 'm4af', '-d', 'alac@16000', '-c', '1'],
  ]);
  await af('speech.aiff', 'speech_flac_mono.flac', [
    ...['-f', 'flac', '-d', 'flac@16000', '-c', '1'],
  ]);
  await af('mono48.wav', 'speech_opus.caf', ['-f', 'caff', '-d', 'opus']);

  final heAac = File('$o/speech_he_aac.m4a').readAsBytesSync();
  // Object type 5 (SBR), 16 kHz core, 2 channels, 32 kHz extension,
  // AAC-LC (2) core, GASpecificConfig 000.
  File('$o/speech_he_aac_explicit.m4a').writeAsBytesSync(
    _replaceAudioSpecificConfig(heAac, [
      (5, 5),
      (8, 4),
      (2, 4),
      (6, 4),
      (2, 5),
    ]),
  );
  // Object type 42 (USAC, xHE-AAC): escape 31, then 42 - 32 = 10.
  File('$o/speech_xhe_aac_signaled.m4a').writeAsBytesSync(
    _replaceAudioSpecificConfig(heAac, [(31, 5), (10, 6), (8, 4), (2, 4)]),
  );

  final lame = await _buildLame(w);
  await _run(lame, [
    '--quiet',
    '-b',
    '48',
    '$w/stereo44.wav',
    '$o/speech_mp3.mp3',
  ]);

  final ffmpeg = await _buildFfmpeg(root, w);
  Future<void> ff(String source, String name, List<String> options) =>
      _run(ffmpeg, [
        ...['-hide_banner', '-loglevel', 'error', '-y', '-i', '$w/$source'],
        ...options,
        '$o/$name',
      ]);
  await ff('mono48.wav', 'speech_opus.opus', [
    ...['-c:a', 'opus', '-strict', '-2', '-b:a', '24k'],
  ]);
  await ff('mono48.wav', 'speech_opus.webm', [
    ...['-c:a', 'opus', '-strict', '-2', '-b:a', '24k'],
  ]);
  // FFmpeg's experimental Vorbis encoder writes silence at -q:a 0.
  await ff('stereo44.wav', 'speech_vorbis.ogg', [
    ...['-c:a', 'vorbis', '-strict', '-2', '-q:a', '1'],
  ]);
  await ff('mono48.wav', 'speech_pcm24_16k.wav', [
    ...['-ar', '16000', '-c:a', 'pcm_s24le'],
  ]);
  stdout.writeln('Wrote $o');
}

/// [heAac] with its AudioSpecificConfig replaced by the [fields], each a
/// value and a bit count, zero-padded to the length of the old one.
Uint8List _replaceAudioSpecificConfig(
  Uint8List heAac,
  List<(int, int)> fields,
) {
  final esds = _indexOf(heAac, 'esds'.codeUnits, 0);
  if (esds < 0) _fail('No esds box in the HE-AAC fixture.');
  // DecoderSpecificInfo: tag 5, then an expandable length.
  var tag = esds + 12;
  while (heAac[tag] != 5) {
    tag++;
  }
  var position = tag + 1;
  var length = 0;
  int byte;
  do {
    byte = heAac[position++];
    length = (length << 7) | (byte & 0x7f);
  } while (byte & 0x80 != 0);
  final bits = StringBuffer();
  for (final (value, width) in fields) {
    bits.write(value.toRadixString(2).padLeft(width, '0'));
  }
  final config = Uint8List(length);
  final text = bits.toString().padRight(length * 8, '0');
  for (var i = 0; i < length; i++) {
    config[i] = int.parse(text.substring(i * 8, i * 8 + 8), radix: 2);
  }
  return Uint8List.fromList(heAac)
    ..setRange(position, position + length, config);
}

int _indexOf(List<int> data, List<int> pattern, int start) {
  for (var i = start; i <= data.length - pattern.length; i++) {
    var match = true;
    for (var j = 0; j < pattern.length && match; j++) {
      match = data[i + j] == pattern[j];
    }
    if (match) return i;
  }
  return -1;
}

Future<String> _buildLame(String work) async {
  final source = '$work/lame-3.100';
  final program = '$source/frontend/lame';
  if (File(program).existsSync()) return program;
  final archive = File('$work/lame-3.100.tar.gz');
  await _run('curl', ['-sSfL', '-o', archive.path, _lameUrl]);
  final digest = sha256.convert(archive.readAsBytesSync()).toString();
  if (digest != _lameSha256) _fail('LAME archive SHA-256 is $digest.');
  await _run('tar', ['-xzf', archive.path, '-C', work]);
  await _run('./configure', ['--disable-shared'], cwd: source);
  await _run('make', ['-j${Platform.numberOfProcessors}'], cwd: source);
  return program;
}

Future<String> _buildFfmpeg(String root, String work) async {
  final build = Directory('$work/ffmpeg')..createSync(recursive: true);
  final program = '${build.path}/ffmpeg';
  if (File(program).existsSync()) return program;
  await _run('$root/third_party/ffmpeg/configure', [
    ...['--disable-everything', '--disable-autodetect', '--disable-doc'],
    ...['--disable-network', '--enable-small', '--enable-swresample'],
    '--enable-protocol=file,pipe',
    '--enable-demuxer=wav',
    '--enable-decoder=pcm_s16le',
    '--enable-encoder=opus,vorbis,pcm_s24le',
    '--enable-muxer=ogg,opus,wav,webm',
    '--enable-filter=aresample,aformat,anull',
  ], cwd: build.path);
  await _run('make', [
    '-j${Platform.numberOfProcessors}',
    'ffmpeg',
  ], cwd: build.path);
  return program;
}

Future<void> _run(String executable, List<String> args, {String? cwd}) async {
  final process = await Process.start(
    executable,
    args,
    workingDirectory: cwd,
    mode: ProcessStartMode.inheritStdio,
  );
  if (await process.exitCode != 0) {
    _fail('$executable ${args.join(' ')} failed.');
  }
}

Never _fail(String message) {
  stderr.writeln('update_audio_fixtures: $message');
  exit(1);
}
