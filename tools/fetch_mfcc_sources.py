"""Fetch pinned upstream frontend and a small deterministic speech fixture set."""
import hashlib
import io
import json
from pathlib import Path
import tarfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
DEST = ROOT / 'model_analysis/mfcc'
REV = '4addd0fa08d216e20637637874e084895f289da4'

def fetch():
    DEST.mkdir(parents=True, exist_ok=True)
    manifest_file = DEST / 'sources.json'
    manifest = json.loads(manifest_file.read_text()) if manifest_file.exists() else {}
    def save(name, data, url):
        digest = hashlib.sha256(data).hexdigest()
        if name in manifest and manifest[name]['sha256'] != digest:
            raise RuntimeError(f'Checksum changed: {name}')
        (DEST / name).write_bytes(data)
        manifest[name] = {'url': url, 'sha256': digest}
    for name in ('get_dataset.py', 'keras_model.py', 'kws_util.py', 'eval_quantized_model.py'):
        target = DEST / name
        if not target.exists():
            url = f'https://raw.githubusercontent.com/mlcommons/tiny/{REV}/benchmark/training/keyword_spotting/{name}'
            save(name, urllib.request.urlopen(url, timeout=60).read(), url)
    # Official Google Speech Commands test archive. Read the archive in order,
    # retaining only the first wav per target; never extract arbitrary paths.
    wanted = {word for word in ('up', 'down', 'stop') if not (DEST / f'{word}.wav').exists()}
    if wanted:
        url = 'https://storage.googleapis.com/download.tensorflow.org/data/speech_commands_test_set_v0.02.tar.gz'
        with urllib.request.urlopen(url, timeout=120) as response:
            with tarfile.open(fileobj=response, mode='r|gz') as archive:
                for member in archive:
                    word = member.name.removeprefix('./').split('/')[0]
                    if word in wanted and member.isfile() and member.name.endswith('.wav'):
                        data = archive.extractfile(member).read()
                        save(f'{word}.wav', data, url + '#' + member.name)
                        wanted.remove(word)
                        print('Saved', word, member.name, len(data), flush=True)
                        if not wanted:
                            break
        if wanted:
            raise RuntimeError(f'Missing words: {wanted}')
    # Pin the TFLM test audio revision on first acquisition.
    for word in ('yes', 'no'):
        name = f'{word}.wav'
        if not (DEST / name).exists():
            if '_tflm_revision' not in manifest:
                req = urllib.request.Request('https://api.github.com/repos/tensorflow/tflite-micro/commits/main',
                                             headers={'User-Agent': 'esp32-mfcc-validation'})
                manifest['_tflm_revision'] = json.load(urllib.request.urlopen(req, timeout=30))['sha']
            url = f"https://raw.githubusercontent.com/tensorflow/tflite-micro/{manifest['_tflm_revision']}/tensorflow/lite/micro/examples/micro_speech/testdata/{word}_1000ms.wav"
            save(name, urllib.request.urlopen(url, timeout=60).read(), url)
    for name, entry in manifest.items():
        if name.startswith('_'):
            continue
        if hashlib.sha256((DEST / name).read_bytes()).hexdigest() != entry['sha256']:
            raise RuntimeError(f'Checksum failed: {name}')
    manifest_file.write_text(json.dumps(manifest, indent=2) + '\n')
    print('All source and WAV hashes verified.')

if __name__ == '__main__':
    fetch()
