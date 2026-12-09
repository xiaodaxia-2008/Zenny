# /// script
# requires-python = ">=3.11"
# ///
import json, pathlib, subprocess, time, urllib.request, wave, io, sys, tempfile, shutil, socket

executable = pathlib.Path(sys.argv[1]).resolve()
source = pathlib.Path(sys.argv[2]).resolve()
models = pathlib.Path(sys.argv[3]).resolve()
with socket.socket() as sock:
    sock.bind(('127.0.0.1', 0))
    port = sock.getsockname()[1]
temporary = tempfile.TemporaryDirectory(prefix='zenny-melo-')
root = pathlib.Path(temporary.name)
config = root / 'resources' / 'misc'
config.mkdir(parents=True)
shutil.copy2(source / 'resources' / 'misc' / 'config.json', config / 'config.json')
user = root / 'zenny-data' / 'config.json'
user.parent.mkdir(parents=True)
user.write_text(json.dumps({'settings': {'apiServerApiKey': 'local-test-key'}}), encoding='utf-8')
url = f'http://127.0.0.1:{port}'
proc = subprocess.Popen([str(executable), '--root', str(root), '--models-dir', str(models), '--port', str(port), '--no-hotkey'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    for _ in range(80):
        try:
            with urllib.request.urlopen(url + '/health', timeout=1):
                pass
            break
        except OSError:
            time.sleep(.1)
    payload = json.dumps({'text': '你好，这是语音合成测试。', 'provider': 'melo'}).encode()
    req = urllib.request.Request(url + '/api/speech', payload, {'Content-Type':'application/json'}, method='POST')
    with urllib.request.urlopen(req, timeout=120) as response:
        wav = response.read()
    with wave.open(io.BytesIO(wav)) as audio:
        assert audio.getnchannels() == 1 and audio.getsampwidth() == 2
        assert audio.getframerate() > 0 and audio.getnframes() > audio.getframerate() // 4
        print('MeloTTS WAV:', audio.getframerate(), 'Hz,', audio.getnframes(), 'frames')
    config_request = urllib.request.Request(url + '/api/config', json.dumps({'ttsProvider': 'melo'}).encode(), {'Content-Type': 'application/json'}, method='POST')
    with urllib.request.urlopen(config_request, timeout=10) as response:
        assert json.load(response)['success']
    for fmt, media in (('pcm', 'audio/pcm'), ('wav', 'audio/wav'), ('mp3', 'audio/mpeg')):
        req = urllib.request.Request(url + '/v1/audio/speech', json.dumps({'input': '你好', 'response_format': fmt}).encode(), {'Content-Type': 'application/json', 'Authorization': 'Bearer local-test-key'}, method='POST')
        with urllib.request.urlopen(req, timeout=120) as response:
            assert response.headers['Content-Type'].startswith(media)
            data = response.read()
            assert data
        if fmt == 'wav':
            with wave.open(io.BytesIO(data)) as audio:
                assert audio.getframerate() == 24000 and audio.getnchannels() == 1
    for payload in ({'input': '   '}, {'input': '你好', 'response_format': 'unsupported'}):
        req = urllib.request.Request(url + '/v1/audio/speech', json.dumps(payload).encode(), {'Content-Type': 'application/json', 'Authorization': 'Bearer local-test-key'}, method='POST')
        try:
            urllib.request.urlopen(req, timeout=10)
            raise AssertionError('invalid speech input was accepted')
        except urllib.error.HTTPError as error:
            assert error.code == 400
    try:
        urllib.request.urlopen(url + '/v1/models', timeout=10)
        raise AssertionError('missing API key was accepted')
    except urllib.error.HTTPError as error:
        assert error.code == 401
finally:
    proc.terminate()
    proc.wait(timeout=10)
    temporary.cleanup()
