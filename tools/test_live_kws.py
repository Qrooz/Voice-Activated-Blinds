"""Record live hardware diagnostics and exercise c/v controls; NO host inference.

No known spoken commands are supplied: this test cannot measure speech accuracy.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import statistics
import time
import serial

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--port', default='COM5')
parser.add_argument('--seconds', type=float, default=45)
args = parser.parse_args()
destination = root / 'model_analysis/live_kws'
destination.mkdir(parents=True, exist_ok=True)
port = serial.Serial()
port.port, port.baudrate, port.timeout = args.port, 115200, 0.1
port.dtr = False
port.rts = False
data = bytearray()
commands = [(args.seconds/3, b'c\n'), (args.seconds*2/3, b'v\n')]
try:
    port.open()
    port.rts = True
    time.sleep(0.15)
    port.rts = False
    started = time.monotonic()
    while time.monotonic() - started < args.seconds:
        elapsed = time.monotonic() - started
        if commands and elapsed >= commands[0][0]:
            port.write(commands.pop(0)[1])
        data.extend(port.read(4096))
finally:
    port.close()
text = data.decode('utf-8', errors='replace')
(destination / 'serial.log').write_text(text, encoding='utf-8')
def fields(line):
    return dict(re.findall(r'(\w+)=([^\s]+)', line))
lines = text.splitlines()
predictions = [fields(line) for line in lines if line.startswith('KWS ')]
diagnostics = [fields(line) for line in lines if line.startswith('DIAG ')]
memory = [fields(line) for line in lines if line.startswith('MEM ')]
scores = [line for line in lines if line.startswith('SCORES ')]
errors = [line for line in lines if line.startswith(('ERROR','HALTED'))]
samples = [int(p['end_sample']) for p in predictions]
intervals = Counter(b-a for a,b in zip(samples,samples[1:]))
stable = all(m['arena_guards']=='PASS' and m['heap_integrity']=='PASS' for m in memory)
loss_free = all(int(d[k])==0 for d in diagnostics for k in
                ('rx_overruns','read_errors','malformed','discarded_reads','dropped_windows','epoch'))
modes = [line for line in lines if line.startswith('MODE ')]
memory_values = [int(m['internal_free']) for m in memory]
summary = {
    'seconds': args.seconds, 'speech_tested': False, 'known_commands_supplied': False,
    'predictions': len(predictions), 'all_class_score_lines': len(scores), 'modes': modes,
    'class_distribution_unlabeled_audio': dict(Counter(p['top'] for p in predictions)),
    'window_sample_intervals': dict(intervals), 'errors': errors,
    'diagnostics': diagnostics, 'memory': memory,
    'all_score_lines_have_12_classes': bool(scores) and all(len(re.findall(r'=.*?\[',s))==12 for s in scores),
    'capture_loss_free': loss_free, 'memory_integrity': stable,
    'reported_internal_heap_span': max(memory_values)-min(memory_values) if memory_values else None,
}
for key in ('prep_ms','invoke_ms','total_ms','age_ms','rms'):
    values = [float(p[key]) for p in predictions]
    if values:
        summary[key] = {'min': min(values), 'mean': statistics.mean(values), 'max': max(values)}
summary['hardware_pass'] = bool(predictions and len(diagnostics)>=3 and memory and scores) and \
    not errors and stable and loss_free and dict(intervals)=={3200:len(samples)-1} and \
    summary['all_score_lines_have_12_classes'] and len(modes)==2
(destination / 'results.json').write_text(json.dumps(summary, indent=2)+'\n')
print(json.dumps({k:v for k,v in summary.items() if k not in ('diagnostics','memory')}, indent=2))
print('Last diagnostics:', diagnostics[-1] if diagnostics else None)
print('Last memory:', memory[-1] if memory else None)
print('Logs:', destination)
raise SystemExit(0 if summary['hardware_pass'] else 1)
