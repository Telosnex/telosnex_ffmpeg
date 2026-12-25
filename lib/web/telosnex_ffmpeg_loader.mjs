// Adapter around Emscripten's generated telosnex_ffmpeg_module.mjs.
//
// This deliberately mirrors lib/src/backend/backend_native.dart: allocate and
// copy input, call the same C ABI once, copy output, then release C memory.
// It is intended to run inside telosnex_ffmpeg_worker.mjs, not on the UI thread.

const ABI_VERSION = 8;
const IMAGE_STRUCT_SIZE = 24; // six wasm32 uint32 fields
const BUFFER_STRUCT_SIZE = 8; // wasm32 pointer + uint32 length
const INFO_STRUCT_SIZE = 32; // eight 32-bit fields
const TRANSCODE_OPTIONS_SIZE = 88; // twenty-two uint32 fields
const ENCODED_IMAGE_STRUCT_SIZE = 20; // pointer + four uint32 fields
const AUDIO_STRUCT_SIZE = 32; // pointer + seven uint32 fields
const STREAM_INFO_STRUCT_SIZE = 8; // two uint32 fields

export async function createTelosnexFfmpeg(moduleFactory) {
  const module = await moduleFactory();
  const abi = module._telosnex_ffmpeg_abi_version();
  if (abi !== ABI_VERSION) {
    throw new Error(`telosnex_ffmpeg ABI mismatch: expected ${ABI_VERSION}, got ${abi}`);
  }

  // Open audio decoders: the decoder pointer to its input in Wasm memory. A
  // handle that is not here never reaches C.
  const audioDecoders = new Map();

  function encodeRgba(image, encoderOptions, encoder) {
    const input = module._malloc(image.bytes.byteLength);
    const output = module._malloc(BUFFER_STRUCT_SIZE);
    try {
      module.HEAPU8.set(image.bytes, input);
      module.HEAPU8.fill(0, output, output + BUFFER_STRUCT_SIZE);
      const status = encoder(
        input,
        image.bytes.byteLength,
        image.width,
        image.height,
        image.stride,
        ...encoderOptions,
        output,
      );
      if (status !== 0) {
        const message = module.UTF8ToString(
          module._telosnex_ffmpeg_error_message(status),
        );
        throw Object.assign(new Error(message), {status});
      }
      const words = new Uint32Array(module.HEAPU8.buffer, output, 2);
      const [data, length] = words;
      return module.HEAPU8.slice(data, data + length);
    } finally {
      module._telosnex_ffmpeg_buffer_release(output);
      module._free(output);
      module._free(input);
    }
  }

  return {
    abiVersion: abi,
    hasFfmpeg: module._telosnex_ffmpeg_has_ffmpeg() !== 0,
    buildInfo: module.UTF8ToString(module._telosnex_ffmpeg_build_info()),

    // The dedicated Worker owns this stream. Termination frees the whole
    // Wasm instance, including the handle and the two scratch buffers.
    openOpus(encode) {
      const state = module._telosnex_ffmpeg_opus_open(encode ? 1 : 0);
      const input = module._malloc(1500 + 5760);
      if (!state || !input) throw new Error('Cannot allocate Opus stream');
      const output = input + 1500;
      return (bytes) => {
        if (bytes.length > 1500) throw new Error('Opus input too large');
        module.HEAPU8.set(bytes, input);
        const size = module._telosnex_ffmpeg_opus_process(
          state, input, bytes.length, output, 5760,
        );
        if (size < 0) {
          throw Object.assign(new Error('Opus packet failed'), {status: size});
        }
        return module.HEAPU8.slice(output, output + size);
      };
    },

    encodeJpeg(
      image,
      quality = 80,
      chroma = 0,
      backgroundColor = 0xffffffff,
    ) {
      return encodeRgba(
        image,
        [quality, chroma, backgroundColor],
        module._telosnex_ffmpeg_encode_jpeg_rgba,
      );
    },

    encodePng(image, compressionLevel = 6) {
      return encodeRgba(
        image,
        [compressionLevel],
        module._telosnex_ffmpeg_encode_png_rgba,
      );
    },

    scaleImage(image, options) {
      const input = module._malloc(image.bytes.byteLength);
      const output = module._malloc(IMAGE_STRUCT_SIZE);
      try {
        module.HEAPU8.set(image.bytes, input);
        module.HEAPU8.fill(0, output, output + IMAGE_STRUCT_SIZE);
        const status = module._telosnex_ffmpeg_scale_rgba(
          input,
          image.bytes.byteLength,
          image.width,
          image.height,
          image.stride,
          options.cropX ?? 0,
          options.cropY ?? 0,
          options.cropWidth ?? 0,
          options.cropHeight ?? 0,
          options.outputWidth,
          options.outputHeight,
          options.filter ?? 3,
          output,
        );
        if (status !== 0) {
          const message = module.UTF8ToString(
            module._telosnex_ffmpeg_error_message(status),
          );
          throw Object.assign(new Error(message), {status});
        }
        const words = new Uint32Array(module.HEAPU8.buffer, output, 6);
        const [data, length, width, height, stride, pixelFormat] = words;
        const bytes = module.HEAPU8.slice(data, data + length);
        return {bytes, width, height, stride, pixelFormat};
      } finally {
        module._telosnex_ffmpeg_image_release(output);
        module._free(output);
        module._free(input);
      }
    },

    probeImage(encoded) {
      const input = module._malloc(encoded.byteLength);
      const output = module._malloc(INFO_STRUCT_SIZE);
      try {
        module.HEAPU8.set(encoded, input);
        module.HEAPU8.fill(0, output, output + INFO_STRUCT_SIZE);
        const status = module._telosnex_ffmpeg_probe_image(
          input,
          encoded.byteLength,
          output,
        );
        if (status !== 0) {
          const message = module.UTF8ToString(
            module._telosnex_ffmpeg_error_message(status),
          );
          throw Object.assign(new Error(message), {status});
        }
        const words = new Uint32Array(module.HEAPU8.buffer, output, 8);
        const signedWords = new Int32Array(module.HEAPU8.buffer, output, 8);
        const [format, width, height, displayWidth, displayHeight, orientation,
          frameCount] = words;
        return {
          format,
          width,
          height,
          displayWidth,
          displayHeight,
          orientation,
          frameCount,
          hasAlpha: signedWords[7],
        };
      } finally {
        module._free(output);
        module._free(input);
      }
    },

    transcodeImage(encoded, options) {
      const input = module._malloc(encoded.byteLength);
      const nativeOptions = module._malloc(TRANSCODE_OPTIONS_SIZE);
      const output = module._malloc(ENCODED_IMAGE_STRUCT_SIZE);
      try {
        module.HEAPU8.set(encoded, input);
        new Uint32Array(module.HEAPU8.buffer, nativeOptions, 22).set([
          options.outputFormat,
          options.maxWidth ?? 0,
          options.maxHeight ?? 0,
          options.applyOrientation === false ? 0 : 1,
          options.cropX ?? 0,
          options.cropY ?? 0,
          options.cropWidth ?? 0,
          options.cropHeight ?? 0,
          options.fillX ?? 0,
          options.fillY ?? 0,
          options.fillWidth ?? 0,
          options.fillHeight ?? 0,
          options.fillColor ?? 0,
          options.jpegQuality ?? 80,
          options.jpegChroma ?? 0,
          options.jpegBackgroundColor ?? 0xffffffff,
          options.pngCompressionLevel ?? 6,
          options.passthroughIfUnchanged ? 1 : 0,
          options.scaleFilter ?? 0,
          options.flatten ? 1 : 0,
          options.backgroundColor ?? 0,
          options.exactSize ? 1 : 0,
        ]);
        module.HEAPU8.fill(
          0,
          output,
          output + ENCODED_IMAGE_STRUCT_SIZE,
        );
        const status = module._telosnex_ffmpeg_transcode_image(
          input,
          encoded.byteLength,
          nativeOptions,
          output,
        );
        if (status !== 0) {
          const message = module.UTF8ToString(
            module._telosnex_ffmpeg_error_message(status),
          );
          throw Object.assign(new Error(message), {status});
        }
        const words = new Uint32Array(module.HEAPU8.buffer, output, 5);
        const [data, length, width, height, format] = words;
        return {
          bytes: module.HEAPU8.slice(data, data + length),
          width,
          height,
          format,
        };
      } finally {
        module._telosnex_ffmpeg_encoded_image_release(output);
        module._free(output);
        module._free(nativeOptions);
        module._free(input);
      }
    },

    decodeAudio(encoded, sampleRate = 16000, channels = 1, maxSeconds = 0) {
      const input = module._malloc(encoded.byteLength);
      const output = module._malloc(AUDIO_STRUCT_SIZE);
      try {
        module.HEAPU8.set(encoded, input);
        module.HEAPU8.fill(0, output, output + AUDIO_STRUCT_SIZE);
        const status = module._telosnex_ffmpeg_decode_audio_pcm16(
          input,
          encoded.byteLength,
          sampleRate,
          channels,
          maxSeconds,
          output,
        );
        if (status !== 0) {
          const message = module.UTF8ToString(
            module._telosnex_ffmpeg_error_message(status),
          );
          throw Object.assign(new Error(message), {status});
        }
        const words = new Uint32Array(module.HEAPU8.buffer, output, 8);
        const [data, length, outputRate, outputChannels, codec, sourceRate,
          sourceChannels, truncated] = words;
        return {
          bytes: module.HEAPU8.slice(data, data + length),
          sampleRate: outputRate,
          channels: outputChannels,
          codec,
          sourceSampleRate: sourceRate,
          sourceChannels,
          truncated: truncated !== 0,
        };
      } finally {
        module._telosnex_ffmpeg_audio_release(output);
        module._free(output);
        module._free(input);
      }
    },

    // Opens a decoder over a copy of encoded in Wasm memory. Both live until
    // releaseAudio. Returns {handle, codec, durationMs}; the handle is the
    // decoder's pointer.
    openAudio(encoded, sampleRate = 16000, channels = 1) {
      const input = module._malloc(encoded.byteLength);
      const out = module._malloc(4 + STREAM_INFO_STRUCT_SIZE);
      try {
        module.HEAPU8.set(encoded, input);
        module.HEAPU8.fill(0, out, out + 4 + STREAM_INFO_STRUCT_SIZE);
        const status = module._telosnex_ffmpeg_audio_decoder_open(
          input,
          encoded.byteLength,
          sampleRate,
          channels,
          out,
          out + 4,
        );
        if (status !== 0) {
          const message = module.UTF8ToString(
            module._telosnex_ffmpeg_error_message(status),
          );
          throw Object.assign(new Error(message), {status});
        }
        const [handle, codec, durationMs] = new Uint32Array(
          module.HEAPU8.buffer, out, 3,
        );
        audioDecoders.set(handle, input);
        return {handle, codec, durationMs};
      } catch (error) {
        module._free(input);
        throw error;
      } finally {
        module._free(out);
      }
    },

    // Like openAudio, for a decoder that readAudio can seek. Zero keeps the
    // source's sample rate or channels.
    openSeekableAudio(encoded, sampleRate = 0, channels = 0) {
      const input = module._malloc(encoded.byteLength);
      const out = module._malloc(20);
      try {
        if (input === 0 || out === 0) {
          throw Object.assign(new Error('out of memory'), {status: -4});
        }
        module.HEAPU8.set(encoded, input);
        module.HEAPU8.fill(0, out, out + 20);
        const status = module._telosnex_ffmpeg_audio_decoder_open_seekable(
          input, encoded.byteLength, sampleRate, channels, out, out + 4,
        );
        if (status !== 0) {
          const message = module.UTF8ToString(
            module._telosnex_ffmpeg_error_message(status),
          );
          throw Object.assign(new Error(message), {status});
        }
        const [handle, codec, rate, outputChannels, frames] = new Uint32Array(
          module.HEAPU8.buffer, out, 5,
        );
        audioDecoders.set(handle, input);
        return {handle, codec, sampleRate: rate, channels: outputChannels, frames};
      } catch (error) {
        module._free(input);
        throw error;
      } finally {
        module._free(out);
      }
    },

    // Seeks to output frame `frame` first, if it is given.
    readAudio(handle, maxFrames, frame) {
      if (!audioDecoders.has(handle)) {
        throw Object.assign(new Error('The audio decoder is released'), {status: -1});
      }
      const output = module._malloc(AUDIO_STRUCT_SIZE);
      try {
        module.HEAPU8.fill(0, output, output + AUDIO_STRUCT_SIZE);
        let status = frame === undefined
          ? 0
          : module._telosnex_ffmpeg_audio_decoder_seek(handle, frame);
        if (status === 0) {
          status = module._telosnex_ffmpeg_audio_decoder_read(
            handle, maxFrames, output,
          );
        }
        if (status !== 0) {
          const message = module.UTF8ToString(
            module._telosnex_ffmpeg_error_message(status),
          );
          throw Object.assign(new Error(message), {status});
        }
        const words = new Uint32Array(module.HEAPU8.buffer, output, 8);
        const [data, length, outputRate, outputChannels, codec, sourceRate,
          sourceChannels] = words;
        return {
          bytes: module.HEAPU8.slice(data, data + length),
          sampleRate: outputRate,
          channels: outputChannels,
          codec,
          sourceSampleRate: sourceRate,
          sourceChannels,
          truncated: false,
        };
      } finally {
        module._telosnex_ffmpeg_audio_release(output);
        module._free(output);
      }
    },

    releaseAudio(handle) {
      const input = audioDecoders.get(handle);
      if (input === undefined) return;
      audioDecoders.delete(handle);
      module._telosnex_ffmpeg_audio_decoder_release(handle);
      module._free(input);
    },

    decodeImage(encoded, maxWidth = 0, maxHeight = 0) {
      const input = module._malloc(encoded.byteLength);
      const output = module._malloc(IMAGE_STRUCT_SIZE);
      try {
        module.HEAPU8.set(encoded, input);
        module.HEAPU8.fill(0, output, output + IMAGE_STRUCT_SIZE);
        const status = module._telosnex_ffmpeg_decode_image_rgba(
          input,
          encoded.byteLength,
          maxWidth,
          maxHeight,
          output,
        );
        if (status !== 0) {
          const message = module.UTF8ToString(
            module._telosnex_ffmpeg_error_message(status),
          );
          throw Object.assign(new Error(message), {status});
        }

        const words = new Uint32Array(module.HEAPU8.buffer, output, 6);
        const [data, length, width, height, stride, pixelFormat] = words;
        // Copy out of growable Wasm linear memory before releasing the image.
        const bytes = module.HEAPU8.slice(data, data + length);
        return {bytes, width, height, stride, pixelFormat};
      } finally {
        module._telosnex_ffmpeg_image_release(output);
        module._free(output);
        module._free(input);
      }
    },

    decodeImageBoxAverage(encoded, maxDimension, alphaMode = 0) {
      const input = module._malloc(encoded.byteLength);
      const output = module._malloc(IMAGE_STRUCT_SIZE);
      try {
        module.HEAPU8.set(encoded, input);
        module.HEAPU8.fill(0, output, output + IMAGE_STRUCT_SIZE);
        const status = module._telosnex_ffmpeg_decode_image_rgba_box_average(
          input,
          encoded.byteLength,
          maxDimension,
          alphaMode,
          output,
        );
        if (status !== 0) {
          const message = module.UTF8ToString(
            module._telosnex_ffmpeg_error_message(status),
          );
          throw Object.assign(new Error(message), {status});
        }

        const words = new Uint32Array(module.HEAPU8.buffer, output, 6);
        const [data, length, width, height, stride, pixelFormat] = words;
        const bytes = module.HEAPU8.slice(data, data + length);
        return {bytes, width, height, stride, pixelFormat};
      } finally {
        module._telosnex_ffmpeg_image_release(output);
        module._free(output);
        module._free(input);
      }
    },
  };
}
