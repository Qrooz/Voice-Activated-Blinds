"""Execute pinned upstream preprocessing, export fixtures/tables; NO host inference."""
import os
os.environ['TF_ENABLE_ONEDNN_OPTS'] = '0'
os.environ['TF_CPP_MIN_LOG_LEVEL'] = '2'
import ast
import argparse
import hashlib
import json
from pathlib import Path
from types import SimpleNamespace
import wave
import numpy as np
import tensorflow as tf
from tensorflow.lite.python import schema_py_generated as schema

ROOT = Path(__file__).resolve().parents[1]
DEST = ROOT / 'model_analysis/mfcc'

def load_function(path, name, namespace, guarded=False):
    tree = ast.parse(path.read_text())
    node = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == name)
    if guarded:
        # Sole modification: define normalization for max<=0 without invalid ops.
        for child in ast.walk(node):
            if isinstance(child, ast.Assign) and ast.unparse(child.value) == 'wav_decoder / tf.reduce_max(wav_decoder)':
                child.value = ast.parse('tf.math.divide_no_nan(wav_decoder, tf.maximum(tf.reduce_max(wav_decoder), 0.0))', mode='eval').body
    module = ast.fix_missing_locations(ast.Module(body=[node], type_ignores=[]))
    exec(compile(module, str(path), 'exec'), namespace)
    return namespace[name]

def c_array(ctype, name, data):
    values = np.asarray(data).flatten()
    def literal(v):
        if ctype == 'float':
            return float(v).hex() + 'f' # Exact float32 bits in portable C++ hex literals.
        return str(int(v))
    return f'alignas(16) const {ctype} {name}[{len(values)}] = {{\n' + ''.join(
        '  ' + ','.join(literal(v) for v in values[i:i+12]) + ',\n'
        for i in range(0, len(values), 12)) + '};\n'

def main():
    assert tf.__version__ == '2.15.1' and np.__version__ == '1.26.4'
    sources = json.loads((DEST / 'sources.json').read_text())
    for name, entry in sources.items():
        if not name.startswith('_'):
            assert hashlib.sha256((DEST / name).read_bytes()).hexdigest() == entry['sha256']
    ns = {'tf': tf, 'np': np}
    settings_func = load_function(DEST / 'keras_model.py', 'prepare_model_settings', ns)
    flags = SimpleNamespace(sample_rate=16000, clip_duration_ms=1000, feature_type='mfcc',
                            window_size_ms=30, window_stride_ms=20, dct_coefficient_count=10)
    settings = settings_func(12, flags)
    upstream = load_function(DEST / 'get_dataset.py', 'get_preprocess_audio_func', ns)(settings, False)
    guarded = load_function(DEST / 'get_dataset.py', 'get_preprocess_audio_func', ns, True)(settings, False)
    model_bytes = (ROOT / 'model_analysis/kws_ref_model.tflite').read_bytes()
    assert hashlib.sha256(model_bytes).hexdigest() == 'aeea436800704fce17b17292e4412630ad856e9d777c044c64ef748a880bd0ae'
    model = schema.Model.GetRootAsModel(model_bytes, 0)
    tensor = model.Subgraphs(0).Tensors(model.Subgraphs(0).Inputs(0))
    assert list(tensor.ShapeAsNumpy()) == [1,49,10,1] and tensor.Type() == schema.TensorType.INT8
    scale = np.float32(tensor.Quantization().Scale(0))
    zero = np.float32(tensor.Quantization().ZeroPoint(0))
    fixtures = {}
    for word in ('up', 'down', 'stop', 'yes', 'no'):
        with wave.open(str(DEST / f'{word}.wav'), 'rb') as wav:
            assert wav.getframerate() == 16000 and wav.getnchannels() == 1 and wav.getsampwidth() == 2
            fixtures[word] = np.frombuffer(wav.readframes(wav.getnframes()), dtype='<i2').copy()
    # Values are PCM16, preserving exact low-amplitude quantization.
    fixtures['quiet_up'] = np.rint(fixtures['up'].astype(np.float64) / 1000).astype(np.int16)
    fixtures['silence'] = np.zeros(16000, np.int16)
    fixtures['negative_dc'] = np.full(16000, -120, np.int16)
    fixtures['nonpositive'] = np.resize(np.array([0,-1,-32768,-50], np.int16), 16000)
    fixtures['one_lsb'] = np.resize(np.array([1,0,-1,0], np.int16), 16000)
    fixtures['impulse'] = np.zeros(16000, np.int16)
    fixtures['impulse'][7500] = 32767
    fixtures['asymmetric'] = np.resize(np.array([1,-30000,0,-2,2,0], np.int16), 16000)
    fixtures['noise'] = np.random.Generator(np.random.PCG64(20261117)).integers(-5000,5001,16000,dtype=np.int16)
    t = np.arange(16000) / 16000
    fixtures['two_tones'] = np.rint(5000*np.sin(2*np.pi*437*t)+3000*np.sin(2*np.pi*1733*t)).astype(np.int16)
    fixtures['short_up'] = fixtures['up'][:12000].copy() # Tests post-normalization zero padding.

    window = tf.signal.hann_window(480, periodic=True, dtype=tf.float32).numpy()
    mel = tf.signal.linear_to_mel_weight_matrix(40,257,16000,20.0,4000.0).numpy()
    # Export mathematical DCT-II coefficients; avoid an FFT-of-identity's tiny
    # numerical residue in what should be the transform's coefficient matrix.
    dct = (np.sqrt(2.0/40) * np.cos(np.pi/40*(np.arange(40)[:,None]+0.5)*np.arange(10)[None,:])).astype(np.float32)
    tables = '#include "mfcc_tables.h"\n' + c_array('float','kMfccWindow',window)
    # Sparse entries from TensorFlow's exact mel matrix; DC is excluded upstream.
    indices = np.argwhere(mel > 0)
    tables += 'const MfccMelEntry kMfccMelEntries[] = {\n' + ''.join(
        f'  {{{b},{m},{float(mel[b,m]).hex()}f}},\n' for b,m in indices) + '};\n'
    tables += f'const size_t kMfccMelEntryCount = {len(indices)};\n'
    tables += c_array('float','kMfccDct',dct)
    (ROOT / 'src/mfcc_tables.cpp').write_text(tables)
    content = '#include "mfcc_fixtures.h"\n'
    records = []
    manifest = {'tensorflow': tf.__version__, 'numpy': np.__version__, 'settings': settings,
                'scale': float(scale), 'zero_point': int(zero), 'fixtures': []}
    for i, (name, pcm) in enumerate(fixtures.items()):
        raw = upstream({'audio': tf.constant(pcm), 'label': tf.constant(0)})['audio'].numpy().reshape(-1)
        safe = guarded({'audio': tf.constant(pcm), 'label': tf.constant(0)})['audio'].numpy().reshape(-1)
        policy = int(pcm.max()) <= 0
        if not policy:
            assert np.array_equal(raw, safe), 'Guard changed defined-domain upstream features'
        assert safe.shape == (490,) and np.isfinite(safe).all()
        affine = safe / scale + zero # float32, operation order matches upstream.
        quant = np.array(affine, dtype=np.int8) # Exact upstream truncating/wrapping cast.
        truncated = np.trunc(affine).astype(np.int32)
        assert np.array_equal(quant, ((truncated+128)%256-128).astype(np.int8))
        wrapped = int(np.count_nonzero((truncated < -128) | (truncated > 127)))
        saturation = int(np.count_nonzero((affine < -128) | (affine > 127)))
        np.savez(DEST / f'{name}.npz', pcm=pcm, upstream=raw, features=safe, quantized=quant)
        with wave.open(str(DEST / f'test_{name}.wav'), 'wb') as wav:
            wav.setparams((1,2,16000,0,'NONE','not compressed'))
            wav.writeframes(pcm.astype('<i2').tobytes())
        content += c_array('int16_t', f'pcm_{i}', pcm)
        content += c_array('float', f'features_{i}', safe)
        content += c_array('int8_t', f'quant_{i}', quant)
        records.append(f'  {{"{name}",pcm_{i},{len(pcm)},features_{i},quant_{i},{str(policy).lower()},{wrapped},{saturation}}},\n')
        manifest['fixtures'].append({'name': name, 'samples': len(pcm), 'guard_policy': policy,
            'upstream_finite': bool(np.isfinite(raw).all()), 'wrap_count': wrapped,
            'out_of_range_before_cast': saturation, 'feature_min': float(safe.min()),
            'feature_max': float(safe.max()), 'pcm_sha256': hashlib.sha256(pcm.tobytes()).hexdigest(),
            'features_sha256': hashlib.sha256(safe.tobytes()).hexdigest(),
            'quantized_sha256': hashlib.sha256(quant.tobytes()).hexdigest()})
        print(name, 'guard=',policy,'upstream_finite=',np.isfinite(raw).all(),'wraps=',wrapped,flush=True)
    content += 'const MfccFixture kMfccFixtures[] = {\n' + ''.join(records) + '};\n'
    content += f'const size_t kMfccFixtureCount = {len(records)};\n'
    (ROOT / 'src/mfcc_fixtures.cpp').write_text(content)
    (DEST / 'reference_manifest.json').write_text(json.dumps(manifest, indent=2)+'\n')
    print('Reference fixtures and exact float32 coefficient tables generated. No host model inference performed.')

if __name__ == '__main__':
    main()
