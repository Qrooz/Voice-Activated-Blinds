"""Inspect this frozen GraphDef without installing TensorFlow (protobuf wire format)."""
from pathlib import Path
import struct

def fields(data):
    pos = 0
    def varint():
        nonlocal pos
        result = shift = 0
        while True:
            byte = data[pos]
            pos += 1
            result |= (byte & 127) << shift
            if byte < 128:
                return result
            shift += 7
    while pos < len(data):
        tag = varint()
        wire = tag & 7
        if wire == 0:
            value = varint()
        elif wire == 2:
            length = varint()
            value = data[pos:pos + length]
            pos += length
        elif wire in (1, 5):
            length = 8 if wire == 1 else 4
            value = data[pos:pos + length]
            pos += length
        else:
            raise ValueError(wire)
        yield tag >> 3, value

def shape(data):
    return [dict(fields(dim)).get(1) for field, dim in fields(data) if field == 2]

def attribute(data):
    result = {}
    for field, value in fields(data):
        if field == 8: # TensorProto
            tensor = dict(fields(value))
            result['tensor'] = {'dtype': tensor.get(1), 'shape': shape(tensor.get(2, b'')),
                                'content_bytes': len(tensor.get(4, b''))}
        elif field == 7:
            result['shape'] = shape(value)
        elif field == 4:
            result['float'] = struct.unpack('<f', value)[0]
        elif field in (2, 3, 5, 6):
            result[field] = value.decode(errors='replace') if isinstance(value, bytes) else value
    return result

for field, node in fields(Path(__file__).with_name('conv_actions_frozen.pb').read_bytes()):
    if field != 1:
        continue
    entries = list(fields(node))
    basics = dict(entries)
    attrs = {}
    for key, value in entries:
        if key == 5:
            entry = dict(fields(value))
            attrs[entry[1].decode()] = attribute(entry[2])
    print(basics[1].decode(), basics[2].decode(), attrs)
