# Audio fixtures

Each file holds the same 5.85 s sentence, spoken by macOS `say` (voice
Samantha). `tool/update_audio_fixtures.dart` writes all of them on macOS:

| File | Codec | Encoder |
|---|---|---|
| `speech_pcm16_16k_mono.wav` | PCM 16-bit, 16 kHz | afconvert. The reference of the similarity checks. |
| `speech_pcm24_16k.wav` | PCM 24-bit, 16 kHz | FFmpeg 9.1 |
| `speech_pcm16_22k.aiff` | PCM 16-bit big-endian, 22.05 kHz | afconvert |
| `speech_ulaw_8k.wav` | G.711 µ-law, 8 kHz | afconvert |
| `speech_aac_lc_stereo.m4a` | AAC-LC stereo, 64 kb/s | afconvert |
| `speech_aac_lc_mono.m4a` | AAC-LC mono, 22.05 kHz, 32 kb/s | afconvert |
| `speech_aac_lc.aac` | AAC-LC in ADTS, 48 kb/s | afconvert |
| `speech_he_aac.m4a` | HE-AAC, implicit signaling, 32 kb/s | afconvert |
| `speech_he_aac_explicit.m4a` | HE-AAC, explicit hierarchical signaling | `speech_he_aac.m4a` with a rewritten AudioSpecificConfig: object type 5 over an AAC-LC core |
| `speech_he_aac_v2.m4a` | HE-AAC v2, 24 kb/s | afconvert |
| `speech_xhe_aac_signaled.m4a` | xHE-AAC signal | `speech_he_aac.m4a` with object type 42. The frames are HE-AAC; the decoder must refuse the stream from the signal |
| `speech_alac_mono.m4a` | ALAC, 16 kHz | afconvert |
| `speech_flac_mono.flac` | FLAC, 16 kHz | afconvert |
| `speech_opus.caf` | Opus in CAF | afconvert |
| `speech_opus.opus` | Opus in Ogg, 24 kb/s | FFmpeg 9.1 native Opus encoder |
| `speech_opus.webm` | Opus in WebM, 24 kb/s | FFmpeg 9.1 native Opus encoder |
| `speech_vorbis.ogg` | Vorbis in Ogg | FFmpeg 9.1 native Vorbis encoder, `-q:a 1` |
| `speech_mp3.mp3` | MP3, 48 kb/s | LAME 3.100 |

No free encoder writes xHE-AAC. A real xHE-AAC stream (the ISO conformance
file `Fd_1_c1_0x03.mp4` of FFmpeg's FATE suite) crashed fdk-aac-free in
`CAacDecoder_Init` before the shim refused object type 42; the signaled
fixture tests that refusal without the conformance file.
