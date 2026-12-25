@TestOn('browser')
library;

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';
import 'package:test/test.dart';

import 'support/browser_test_support.dart';
import 'support/transcode_cases.dart';

void main() {
  setUpAll(() => TelosnexFfmpegWeb.workerUri = servedWorkerUri);
  tearDownAll(() => TelosnexFfmpegWeb.workerUri = null);
  defineTranscodeCases();
}
