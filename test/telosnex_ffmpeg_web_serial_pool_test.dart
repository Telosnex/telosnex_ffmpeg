@TestOn('browser')
library;

import 'dart:typed_data';

import 'package:telosnex_ffmpeg/telosnex_ffmpeg.dart';
import 'package:test/test.dart';

Uint8List _requestBytes(int delay, int value, List<int> marker) =>
    Uint8List.fromList([delay, value, ...marker]);

void main() {
  setUpAll(() {
    TelosnexFfmpegWeb.workerCount = 1;
    TelosnexFfmpegWeb.workerUri = Uri.parse('support/pool_test_worker.mjs');
  });

  tearDownAll(() {
    TelosnexFfmpegWeb.workerCount = 2;
    TelosnexFfmpegWeb.workerUri = null;
  });

  test('one Worker runs operations serially', () async {
    final marker = List<int>.generate(
      6,
      (index) => DateTime.now().microsecondsSinceEpoch >> (index * 8) & 0xff,
    );

    final results = await Future.wait([
      TelosnexFfmpeg.probeImage(_requestBytes(60, 10, marker)),
      TelosnexFfmpeg.probeImage(_requestBytes(60, 11, marker)),
    ]);

    expect(results.map((result) => result.width), [10, 11]);
  });

  test(
    'the central queue dispatches waiting operations in FIFO order',
    () async {
      final completionOrder = <int>[];
      Future<void> run(int delay, int value) async {
        await TelosnexFfmpeg.probeImage(
          _requestBytes(delay, value, [value, 91, 37]),
        );
        completionOrder.add(value);
      }

      await Future.wait([run(80, 10), run(0, 20), run(0, 30), run(0, 40)]);
      expect(completionOrder, [10, 20, 30, 40]);
    },
  );

  test('an FFmpeg error does not stop its Worker', () async {
    await expectLater(
      TelosnexFfmpeg.probeImage(_requestBytes(254, 1, [2, 3, 4])),
      throwsA(
        isA<FfmpegException>().having((error) => error.status, 'status', -6),
      ),
    );

    final result = await TelosnexFfmpeg.probeImage(
      _requestBytes(0, 73, [5, 6, 7]),
    );
    expect(result.width, 73);
  });

  test('a failed Worker is replaced once', () async {
    final failed = expectLater(
      TelosnexFfmpeg.probeImage(_requestBytes(255, 1, [8, 9, 10])),
      throwsA(
        isA<FfmpegException>().having((error) => error.status, 'status', -2),
      ),
    );
    final queued = TelosnexFfmpeg.probeImage(
      _requestBytes(0, 83, [11, 12, 13]),
    );

    await failed;
    expect((await queued).width, 83);
  });
  test(
    'worker loss fails its queued read but not an unrelated probe',
    () async {
      final decoder = await TelosnexFfmpeg.openAudio(Uint8List(8));
      final lost = throwsA(
        isA<FfmpegException>().having((e) => e.status, 'status', -2),
      );
      final crash = expectLater(
        TelosnexFfmpeg.probeImage(_requestBytes(255, 1, [1])),
        lost,
      );
      // The public probe awaits backend initialization before enqueueing.
      // Drain those microtasks before submitting the owner-bound read.
      await Future<void>.delayed(Duration.zero);
      final read = expectLater(
        decoder.read(const Duration(milliseconds: 20)),
        lost,
      );
      final next = TelosnexFfmpeg.probeImage(_requestBytes(0, 93, [2]));
      await Future.wait([crash, read]);
      await decoder.release();
      expect((await next).width, 93);
    },
  );
}
