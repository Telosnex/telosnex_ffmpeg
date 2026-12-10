import 'dart:io';

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';

Future<void> main() async {
  final encoded = await File(
    '../test/fixtures/image_formats/sources/test.jpg',
  ).readAsBytes();
  final decoded = await TelosnexFfmpeg.decodeImage(
    encoded,
    maxWidth: 96,
    maxHeight: 96,
  );
  stdout.writeln('${decoded.width}x${decoded.height}');
}
