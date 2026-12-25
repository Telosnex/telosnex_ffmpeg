/// FFmpeg behind one asynchronous Dart API.
///
/// Native platforms use a code asset through `dart:ffi`; browsers use a
/// separately compiled C/WebAssembly module behind the same API.
library;

export 'src/ffmpeg.dart'
    show
        AudioDecoder,
        OpusDecoder,
        OpusEncoder,
        SeekableAudioDecoder,
        TelosnexFfmpeg;
export 'src/web_config.dart' show TelosnexFfmpegWeb;
export 'src/models.dart'
    show
        AudioCodec,
        BoxAverageAlphaMode,
        EncodedImage,
        FfmpegCapabilities,
        FfmpegException,
        FfmpegRuntime,
        ImageCrop,
        ImageFillRect,
        ImageFormat,
        ImageInfo,
        ImageOrientation,
        ImageOutput,
        JpegChroma,
        JpegImageOutput,
        PcmAudio,
        PngImageOutput,
        RgbaImage,
        ScaleFilter;
