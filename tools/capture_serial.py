"""Capture UART diagnostics; --reset toggles RTS to reset the connected board."""
import argparse
from pathlib import Path
import time
import serial

parser = argparse.ArgumentParser()
parser.add_argument('--port', default='COM5')
parser.add_argument('--seconds', type=float, default=25)
parser.add_argument('--reset', action='store_true')
parser.add_argument('--output', default='model_analysis/milestone1_serial.log')
args = parser.parse_args()
port = serial.Serial()
port.port, port.baudrate, port.timeout = args.port, 115200, 0.2
port.dtr = False
port.rts = False
data = bytearray()
try:
    port.open()
    if args.reset:
        port.rts = True
        time.sleep(0.15)
        port.rts = False
    end = time.monotonic() + args.seconds
    while time.monotonic() < end:
        data.extend(port.read(4096))
finally:
    port.close()
text = data.decode('utf-8', errors='replace')
Path(args.output).write_text(text, encoding='utf-8')
print(text.encode('ascii', errors='replace').decode())
print('Saved:', args.output)
