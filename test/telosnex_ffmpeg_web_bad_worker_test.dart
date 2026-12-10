@TestOn('browser')
library;

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';
import 'package:test/test.dart';

import 'support/browser_test_support.dart';

void main() {
  test('invalid pools fail initialization and do not poison retries', () async {
    TelosnexFfmpegWeb.workerCount = 0;
    await expectLater(TelosnexFfmpeg.capabilities, throwsRangeError);

    TelosnexFfmpegWeb.workerCount = 2;
    TelosnexFfmpegWeb.workerUri = Uri.parse('support/abi_mismatch_worker.mjs');
    await expectLater(
      TelosnexFfmpeg.capabilities,
      throwsA(
        isA<StateError>().having(
          (error) => error.message,
          'message',
          contains('ABI mismatch'),
        ),
      ),
    );

    TelosnexFfmpegWeb.workerUri = Uri.parse(
      'packages/telosnex_ffmpeg/web/missing.mjs',
    );
    await expectLater(
      TelosnexFfmpeg.capabilities,
      throwsA(
        isA<FfmpegException>()
            .having((error) => error.status, 'status', -2)
            .having(
              (error) => error.message,
              'message',
              contains('missing.mjs'),
            ),
      ),
    );

    TelosnexFfmpegWeb.workerUri = servedWorkerUri;
    expect(
      (await TelosnexFfmpeg.capabilities).runtime,
      FfmpegRuntime.webAssembly,
    );
    TelosnexFfmpegWeb.workerCount = 2;
    TelosnexFfmpegWeb.workerUri = null;
  });
}
