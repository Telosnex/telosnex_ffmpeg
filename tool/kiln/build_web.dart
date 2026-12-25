/// Builds the telosnex_ffmpeg web runtime: the pinned libaom (AV1 decoder
/// only), libopus, fdk-aac-free and FFmpeg as Wasm libraries, then the shim as one
/// Emscripten ES module,
/// telosnex_ffmpeg_module.mjs and telosnex_ffmpeg_module.wasm in --out.
///
/// The kiln release workflow runs it in the pinned emscripten/emsdk:5.0.0
/// image (kiln ADR 002 D10). --toolchain-file gets the Emscripten version
/// for web.json. For a local build, activate Emscripten
/// 5.0.0 or put it at ../emsdk, then install the files with
///
///     dart run tool/kiln/build_web.dart --out /tmp/telosnex_ffmpeg_web
///     dart run kiln:web install-dev --from /tmp/telosnex_ffmpeg_web
library;

import 'dart:io';

import 'package:crypto/crypto.dart';

const _usage =
    'dart run tool/kiln/build_web.dart --out <dir> [--work <dir>] '
    '[--toolchain-file <file>]\n'
    '  --out             Directory for the two generated files.\n'
    '  --work            Directory for the libaom and FFmpeg builds. Default: '
    r'build/, or $RUNNER_TEMP/telosnex-ffmpeg-web-build in GitHub Actions.'
    '\n'
    '  --toolchain-file  Gets the Emscripten version.';

const _outputs = ['telosnex_ffmpeg_module.mjs', 'telosnex_ffmpeg_module.wasm'];
const _emscripten = '5.0.0 (a7c5deabd7c88ba1c38ebe988112256775f944c6)';

const _exportedFunctions = [
  '_malloc',
  '_free',
  '_telosnex_ffmpeg_abi_version',
  '_telosnex_ffmpeg_opus_open',
  '_telosnex_ffmpeg_opus_process',
  '_telosnex_ffmpeg_opus_release',
  '_telosnex_ffmpeg_build_info',
  '_telosnex_ffmpeg_has_ffmpeg',
  '_telosnex_ffmpeg_probe_image',
  '_telosnex_ffmpeg_decode_image_rgba',
  '_telosnex_ffmpeg_decode_image_rgba_box_average',
  '_telosnex_ffmpeg_encode_jpeg_rgba',
  '_telosnex_ffmpeg_encode_png_rgba',
  '_telosnex_ffmpeg_scale_rgba',
  '_telosnex_ffmpeg_transcode_image',
  '_telosnex_ffmpeg_decode_audio_pcm16',
  '_telosnex_ffmpeg_audio_release',
  '_telosnex_ffmpeg_audio_decoder_open',
  '_telosnex_ffmpeg_audio_decoder_open_seekable',
  '_telosnex_ffmpeg_audio_decoder_seek',
  '_telosnex_ffmpeg_audio_decoder_read',
  '_telosnex_ffmpeg_audio_decoder_release',
  '_telosnex_ffmpeg_image_release',
  '_telosnex_ffmpeg_buffer_release',
  '_telosnex_ffmpeg_encoded_image_release',
  '_telosnex_ffmpeg_error_message',
];

const _aomHeaders = [
  'aom.h',
  'aom_codec.h',
  'aom_decoder.h',
  'aom_frame_buffer.h',
  'aom_image.h',
  'aom_integer.h',
  'aomdx.h',
];

Future<void> main(List<String> args) async {
  final options = _parse(args);
  final root = Directory.fromUri(
    Platform.script.resolve('../..'),
  ).absolute.path;
  final out = Directory(options['out']!).absolute;
  final runnerTemp = Platform.environment['RUNNER_TEMP'];
  final work = Directory(
    options['work'] ??
        (runnerTemp == null
            ? '$root/build'
            : '$runnerTemp/telosnex-ffmpeg-web-build'),
  ).absolute.path;
  if (await out.exists()) {
    await for (final entity in out.list()) {
      final name = entity.uri.pathSegments.lastWhere((s) => s.isNotEmpty);
      if (!_outputs.contains(name)) _fail('--out holds other files: $name');
    }
  }
  await out.create(recursive: true);

  final emsdkEnv = await _emsdkEnvironment(root);
  final jobs =
      '${Platform.environment['TELOSNEX_FFMPEG_BUILD_JOBS'] ?? Platform.numberOfProcessors}';
  Future<void> run(
    List<String> command, {
    String? cwd,
    Map<String, String> env = const {},
  }) => _run(command, cwd: cwd ?? root, emsdkEnv: emsdkEnv, env: env);

  final version = await _output(['emcc', '--version'], root, emsdkEnv);
  if (!version.split('\n').first.contains(_emscripten)) {
    _fail(
      'Emscripten $_emscripten is required, found: ${version.split('\n').first}',
    );
  }

  if (options['toolchain-file'] case final path?) {
    await File(path).writeAsString('Emscripten $_emscripten\n');
  }

  await run(['bash', 'tool/fetch_native_sources.sh']);
  final opusBuild = '$work/opus-wasm';
  await run([
    'emcmake',
    'cmake',
    '-S',
    '$root/third_party/opus',
    '-B',
    opusBuild,
    '-DCMAKE_BUILD_TYPE=Release',
    '-DOPUS_DISABLE_INTRINSICS=ON',
    '-DOPUS_STACK_PROTECTOR=OFF',
  ]);
  await run([
    'cmake',
    '--build',
    opusBuild,
    '--target',
    'opus',
    '--parallel',
    jobs,
  ]);

  // libaom: AV1 decoder only, no threads, no runtime CPU detection.
  final aomSource = '$root/third_party/aom';
  final aomBuild = '$work/aom-wasm';
  final aomPrefix = '$aomBuild/install';
  await Directory(aomBuild).create(recursive: true);
  await run([
    'emcmake',
    'cmake',
    '-S',
    aomSource,
    '-B',
    aomBuild,
    '-DCMAKE_BUILD_TYPE=Release',
    '-DCMAKE_INSTALL_PREFIX=$aomPrefix',
    '-DBUILD_SHARED_LIBS=OFF',
    '-DAOM_TARGET_CPU=generic',
    '-DENABLE_DOCS=OFF',
    // libaom 3.15 builds aomdec and aomenc unless ENABLE_APPS is off.
    '-DENABLE_APPS=OFF',
    '-DENABLE_EXAMPLES=OFF',
    '-DENABLE_TESTS=OFF',
    '-DENABLE_TOOLS=OFF',
    '-DCONFIG_AV1_DECODER=1',
    '-DCONFIG_AV1_ENCODER=0',
    '-DCONFIG_MULTITHREAD=0',
    '-DCONFIG_RUNTIME_CPU_DETECT=0',
    '-DCONFIG_WEBM_IO=0',
    '-DAOM_EXTRA_C_FLAGS=-O3',
    '-DAOM_EXTRA_CXX_FLAGS=-O3',
  ]);
  await run([
    'cmake',
    '--build',
    aomBuild,
    '--target',
    'aom',
    '--parallel',
    jobs,
  ]);
  // The decoder-only Emscripten configuration makes no aom.pc, so its install
  // target fails. Install the archive and the public decoder headers.
  await Directory('$aomPrefix/include/aom').create(recursive: true);
  await Directory('$aomPrefix/lib').create(recursive: true);
  await File('$aomBuild/libaom.a').copy('$aomPrefix/lib/libaom.a');
  for (final header in _aomHeaders) {
    await File('$aomSource/aom/$header').copy('$aomPrefix/include/aom/$header');
  }

  // fdk-aac-free: the AAC-LC decoder of FFmpeg's libfdk_aac.
  final fdkAacBuild = '$work/fdk-aac-wasm';
  final fdkAacPrefix = '$fdkAacBuild/install';
  await run([
    'emcmake',
    'cmake',
    '-S',
    '$root/tool/fdk_aac',
    '-B',
    fdkAacBuild,
    '-DFDK_AAC_SOURCE=$root/third_party/fdk-aac',
    '-DCMAKE_BUILD_TYPE=Release',
    '-DCMAKE_INSTALL_PREFIX=$fdkAacPrefix',
    '-DCMAKE_CXX_FLAGS=-O3',
  ]);
  await run(['cmake', '--build', fdkAacBuild, '--parallel', jobs]);
  await run(['cmake', '--install', fdkAacBuild]);

  // FFmpeg: still-image decoders, the JPEG and PNG encoders, and the audio
  // decoders of tool/build_native_artifact.sh.
  final audio = await _audioComponents(root);
  final ffmpegBuild = '$work/ffmpeg-wasm';
  final ffmpegPrefix = '$ffmpegBuild/install';
  await Directory(ffmpegBuild).create(recursive: true);
  final ffmpegEnv = {'AOM_PREFIX': aomPrefix, 'FDK_AAC_PREFIX': fdkAacPrefix};
  await run(
    [
      'emconfigure',
      '$root/third_party/ffmpeg/configure',
      '--prefix=$ffmpegPrefix',
      '--target-os=none',
      '--arch=x86_32',
      '--enable-cross-compile',
      '--cc=emcc',
      '--cxx=em++',
      '--objcc=emcc',
      '--dep-cc=emcc',
      '--ar=emar',
      '--ranlib=emranlib',
      '--nm=emnm',
      '--pkg-config=$root/tool/pkg_config_pinned.sh',
      '--pkg-config-flags=--static',
      '--enable-static',
      '--disable-shared',
      '--disable-asm',
      '--disable-stripping',
      '--disable-programs',
      '--disable-doc',
      '--disable-debug',
      '--disable-runtime-cpudetect',
      '--disable-autodetect',
      '--disable-pthreads',
      '--disable-w32threads',
      '--disable-os2threads',
      '--disable-network',
      '--disable-iconv',
      '--disable-bzlib',
      '--disable-lzma',
      '--enable-zlib',
      '--disable-avdevice',
      '--disable-avfilter',
      '--enable-avformat',
      '--enable-swresample',
      '--disable-everything',
      '--enable-libaom',
      '--enable-libfdk_aac',
      '--enable-decoder=mjpeg,png,apng,webp,webp_anim,gif,bmp,tiff,psd,libaom_av1',
      '--enable-decoder=${audio.decoders}',
      '--enable-encoder=mjpeg,png',
      '--enable-demuxer=image_jpeg_pipe,image_png_pipe,apng,image_webp_pipe,'
          'webp_anim,image_gif_pipe,image_bmp_pipe,image_tiff_pipe,'
          'image_psd_pipe,ico,mov',
      '--enable-demuxer=${audio.demuxers}',
      '--enable-parser=${audio.parsers}',
      '--enable-small',
      '--extra-cflags=-O3 -sUSE_ZLIB=1',
      '--extra-ldflags=-sUSE_ZLIB=1',
    ],
    cwd: ffmpegBuild,
    env: ffmpegEnv,
  );
  // FFmpeg's own AAC decoders include HE-AAC, HE-AAC v2 and xHE-AAC, which
  // are under patent. AAC decodes only through fdk-aac-free.
  final components = await File(
    '$ffmpegBuild/config_components.h',
  ).readAsString();
  for (final decoder in [
    'AAC',
    'AAC_FIXED',
    'AAC_LATM',
    'AAC_AT',
    'AAC_MEDIACODEC',
  ]) {
    if (!components.contains('#define CONFIG_${decoder}_DECODER 0\n')) {
      _fail("FFmpeg's $decoder decoder must stay disabled.");
    }
  }
  if (!components.contains('#define CONFIG_LIBFDK_AAC_DECODER 1\n')) {
    _fail('The libfdk_aac decoder is not enabled.');
  }
  await run(
    [
      'emmake',
      'make',
      '-j$jobs',
      'libavformat/libavformat.a',
      'libavcodec/libavcodec.a',
      'libavutil/libavutil.a',
      'libswscale/libswscale.a',
      'libswresample/libswresample.a',
    ],
    cwd: ffmpegBuild,
    env: ffmpegEnv,
  );
  await run(
    ['emmake', 'make', 'install-libs', 'install-headers'],
    cwd: ffmpegBuild,
    env: ffmpegEnv,
  );

  await run([
    'emcc',
    '$root/src/telosnex_ffmpeg.c',
    '$root/src/opus.c',
    '-I$root/third_party/opus/include',
    '$opusBuild/libopus.a',
    '-sSTACK_SIZE=1048576',
    '-I$root/src',
    '-I$ffmpegPrefix/include',
    '-DTELOSNEX_FFMPEG_WITH_FFMPEG=1',
    '$ffmpegPrefix/lib/libavformat.a',
    '$ffmpegPrefix/lib/libavcodec.a',
    '$ffmpegPrefix/lib/libswscale.a',
    '$ffmpegPrefix/lib/libswresample.a',
    '$ffmpegPrefix/lib/libavutil.a',
    '$fdkAacPrefix/lib/libfdk-aac.a',
    '$aomPrefix/lib/libaom.a',
    '-lm',
    '-O3',
    '--no-entry',
    '-sMODULARIZE=1',
    '-sEXPORT_ES6=1',
    '-sENVIRONMENT=web,worker,node',
    '-sALLOW_MEMORY_GROWTH=1',
    '-sFILESYSTEM=0',
    '-sUSE_ZLIB=1',
    '-sEXPORTED_FUNCTIONS=${_exportedFunctions.join(',')}',
    '-sEXPORTED_RUNTIME_METHODS=UTF8ToString,HEAPU8',
    '-o',
    '${out.path}/${_outputs.first}',
  ]);

  stdout.writeln('Built:');
  for (final name in _outputs) {
    final file = File('${out.path}/$name');
    if (!file.existsSync()) _fail('Expected output not found: ${file.path}');
    final bytes = await file.readAsBytes();
    stdout.writeln('  ${sha256.convert(bytes)}  ${bytes.length}  $name');
  }
}

final class _AudioComponents {
  const _AudioComponents(this.decoders, this.demuxers, this.parsers);

  final String decoders;
  final String demuxers;
  final String parsers;
}

/// The audio decoders, demuxers and parsers of tool/build_native_artifact.sh,
/// so the web and native builds decode the same formats.
Future<_AudioComponents> _audioComponents(String root) async {
  final script = await File(
    '$root/tool/build_native_artifact.sh',
  ).readAsString();
  String list(String name) {
    final match = RegExp(
      '^$name=([a-z0-9_,]+)\$',
      multiLine: true,
    ).firstMatch(script);
    if (match == null) _fail('$name is missing in build_native_artifact.sh');
    return match.group(1)!;
  }

  return _AudioComponents(
    list('audio_decoders'),
    list('audio_demuxers'),
    list('audio_parsers'),
  );
}

Map<String, String> _parse(List<String> args) {
  final options = <String, String>{};
  for (var i = 0; i < args.length; i++) {
    final name = switch (args[i]) {
      '-h' || '--help' => _exitHelp(),
      '--out' => 'out',
      '--work' => 'work',
      '--toolchain-file' => 'toolchain-file',
      _ => _fail('Unknown argument: ${args[i]}\n$_usage'),
    };
    if (i + 1 == args.length) _fail('${args[i]} needs a value.\n$_usage');
    options[name] = args[++i];
  }
  if (options['out'] == null) _fail('Pass --out.\n$_usage');
  return options;
}

Never _exitHelp() {
  stdout.writeln(_usage);
  exit(0);
}

/// Null if the emcc on the PATH is the pinned version, else
/// ../emsdk/emsdk_env.sh, which each command then sources.
Future<String?> _emsdkEnvironment(String root) async {
  final probe = await Process.run('bash', ['-c', 'emcc --version']);
  if (probe.exitCode == 0 && '${probe.stdout}'.contains(_emscripten)) {
    return null;
  }
  final env = File('$root/../emsdk/emsdk_env.sh');
  if (env.existsSync()) return env.absolute.path;
  _fail(
    'Emscripten $_emscripten not found. Activate it, or put it at '
    '${env.parent.path}.',
  );
}

List<String> _wrap(List<String> command, String? emsdkEnv) => emsdkEnv == null
    ? command
    : [
        'bash',
        '-c',
        'source "\$0" > /dev/null && exec "\$@"',
        emsdkEnv,
        ...command,
      ];

Future<String> _output(
  List<String> command,
  String cwd,
  String? emsdkEnv,
) async {
  final c = _wrap(command, emsdkEnv);
  final result = await Process.run(
    c.first,
    c.skip(1).toList(),
    workingDirectory: cwd,
    environment: {if (emsdkEnv != null) 'EMSDK_QUIET': '1'},
  );
  if (result.exitCode != 0) {
    _fail('${command.join(' ')} failed: ${result.stderr}');
  }
  return '${result.stdout}';
}

Future<void> _run(
  List<String> command, {
  required String cwd,
  required String? emsdkEnv,
  Map<String, String> env = const {},
}) async {
  stdout.writeln('+ ${command.join(' ')}');
  final c = _wrap(command, emsdkEnv);
  final process = await Process.start(
    c.first,
    c.skip(1).toList(),
    workingDirectory: cwd,
    environment: {...env, if (emsdkEnv != null) 'EMSDK_QUIET': '1'},
    mode: ProcessStartMode.inheritStdio,
  );
  final code = await process.exitCode;
  if (code != 0) _fail('${command.first} failed with exit code $code.');
}

Never _fail(String message) {
  stderr.writeln('build_web: $message');
  exit(1);
}
