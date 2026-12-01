"""Read the reference TFLite's shapes and quantization without extra packages."""
from pathlib import Path
import struct

b = Path(__file__).with_name('kws_ref_model.tflite').read_bytes()
def read(fmt, p):
    return struct.unpack_from('<' + fmt, b, p)[0]
def field(t, i):
    v = t - read('i', t)
    o = 4 + 2 * i
    offset = read('H', v + o) if o < read('H', v) else 0
    return t + offset if offset else 0
def indirect(p):
    return p + read('I', p) if p else 0
def vector(t, i, fmt='i', tables=False):
    p = indirect(field(t, i))
    if not p:
        return []
    return [indirect(p + 4 + j * 4) if tables else
            read(fmt, p + 4 + j * struct.calcsize('<' + fmt))
            for j in range(read('I', p))]
def string(t, i):
    p = indirect(field(t, i))
    return b[p + 4:p + 4 + read('I', p)].decode() if p else ''
def scalar(t, i, fmt='i', default=0):
    p = field(t, i)
    return read(fmt, p) if p else default

assert b[4:8] == b'TFL3'
m = read('I', 0)
g = vector(m, 2, tables=True)[0]
tensors = vector(g, 0, tables=True)
codes = [scalar(t, 3, default=scalar(t, 0, 'b')) for t in vector(m, 1, tables=True)]
shapes = [vector(t, 0) for t in tensors]
print('File bytes:', len(b))
for role, ids in [('INPUT', vector(g, 1)), ('OUTPUT', vector(g, 2))]:
    for i in ids:
        t = tensors[i]
        q = indirect(field(t, 4))
        print(role, i, string(t, 3), shapes[i], 'type', scalar(t, 1, 'b'),
              'scales', vector(q, 2, 'f') if q else [], 'zero_points', vector(q, 3, 'q') if q else [])
macs = 0
for op in vector(g, 3, tables=True):
    code = codes[scalar(op, 0, 'I')]
    ins, outs = vector(op, 1), vector(op, 2)
    output = shapes[outs[0]]
    n = 0
    if code in (3, 4): # CONV_2D, DEPTHWISE_CONV_2D
        weight = shapes[ins[1]]
        n = output[1] * output[2] * output[3] * weight[1] * weight[2]
        if code == 3:
            n *= weight[3]
    elif code == 9: # FULLY_CONNECTED
        weight = shapes[ins[1]]
        n = weight[0] * weight[1]
    macs += n
    print('OP', code, [shapes[i] for i in ins if i >= 0], '->', output, 'MACs', n)
print('Conv/FC MACs:', macs)
print('Largest INT8 tensor bytes:', max(__import__('math').prod(shapes[i]) for i,t in enumerate(tensors) if scalar(t,1,'b')==9))
