# /// script
# requires-python = ">=3.11"
# ///
import pathlib
import subprocess
import sys
import tempfile
import wave

binary = pathlib.Path(sys.argv[1]).resolve()
root = pathlib.Path(sys.argv[2]).resolve()
wav = root / 'models/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17/test_wavs/zh.wav'
if not wav.is_file() or not (wav.parent.parent / 'model.int8.onnx').is_file():
    print('SenseVoice model or test fixture is unavailable')
    sys.exit(77)
with tempfile.TemporaryDirectory(prefix='zenny-asr-stream-') as temporary:
    pcm = pathlib.Path(temporary) / 'sample.pcm'
    with wave.open(str(wav), 'rb') as source:
        if (source.getnchannels(), source.getsampwidth(), source.getframerate()) != (1, 2, 16000):
            raise RuntimeError('unexpected ASR fixture format')
        pcm.write_bytes(source.readframes(source.getnframes()))
    subprocess.run([str(binary), str(root), str(pcm), *sys.argv[3:]], check=True)
