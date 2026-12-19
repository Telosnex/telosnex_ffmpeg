/// Checks the upstream source pins and the build profile in
/// native_artifacts/manifest.json. The native libraries are in
/// native_artifacts/prebuilt.json and the web files in
/// native_artifacts/web.json; `dart run kiln:check` verifies both.
library;

import 'dart:convert';
import 'dart:io';

const _expectedSources = {
  'ffmpeg': '74e4393595cf2b5857f0da925c4e0dd74ea306e5',
  'libaom': 'b141d9c45db236335351c8a4b2a14b3ade27c937',
  'zlib': '99623ef7097352da7993ba614161fd6a311e046e',
  'opus': '22244de5a79bd1d6d623c32e72bf1954b56235be',
  'fdk-aac': '9896ddc0d08bb3f764f01d5e372bec1c068ad8f5',
};

Future<void> main() async {
  final root = File.fromUri(Platform.script).parent.parent;
  final manifestFile = File('${root.path}/native_artifacts/manifest.json');
  final decoded = jsonDecode(await manifestFile.readAsString());
  if (decoded is! Map<String, Object?> ||
      decoded['schema'] != 1 ||
      decoded['profile'] != 11) {
    throw const FormatException('Unsupported artifact manifest/profile');
  }

  final sources = decoded['sources'];
  if (sources is! Map<String, Object?> ||
      sources.length != _expectedSources.length ||
      _expectedSources.entries.any(
        (entry) => sources[entry.key] != entry.value,
      )) {
    throw const FormatException('Unexpected production source pins');
  }

  if (decoded.containsKey('artifacts')) {
    throw const FormatException(
      'Native libraries belong in native_artifacts/prebuilt.json',
    );
  }
  for (final key in const ['web', 'toolchains']) {
    if (decoded.containsKey(key)) {
      throw FormatException(
        '$key: the web files belong in native_artifacts/web.json '
        '(kiln ADR 002). kiln:check verifies them.',
      );
    }
  }
  stdout.writeln('OK sources and profile');
}
