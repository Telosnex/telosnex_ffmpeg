import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';

import 'browser_test_support.dart';

void configureSyntheticTestPlatform() {
  TelosnexFfmpegWeb.workerUri = servedWorkerUri;
}
