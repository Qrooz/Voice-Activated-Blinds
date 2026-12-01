"""Exercise policy startup, compact/verbose/config/trial UART controls on board.
The automatically requested silence trial is NOT human-verified accuracy data.
"""
from pathlib import Path
import argparse
import json
import re
import time
import serial

parser=argparse.ArgumentParser()
parser.add_argument('--port',default='COM5')
args=parser.parse_args()
root=Path(__file__).resolve().parents[1]
destination=root/'model_analysis/command_kws/hardware'
destination.mkdir(parents=True,exist_ok=True)
port=serial.Serial()
port.port,port.baudrate,port.timeout=args.port,115200,0.1
port.dtr=False; port.rts=False
schedule=[(3,b'config\n'),(4,b'set up 0.70\n'),(5,b'v\n'),(7,b'c\n'),
          (9,b'trial silence 2000\n'),(14,b'stats\n')]
data=bytearray()
try:
    port.open(); port.rts=True; time.sleep(0.15); port.rts=False
    started=time.monotonic()
    while time.monotonic()-started<25:
        if schedule and time.monotonic()-started>=schedule[0][0]: port.write(schedule.pop(0)[1])
        data.extend(port.read(4096))
finally:
    port.close()
text=data.decode('utf-8',errors='replace')
(destination/'serial.log').write_text(text,encoding='utf-8')
lines=text.splitlines()
def fields(line): return dict(re.findall(r'(\w+)=([^\s]+)',line))
diags=[fields(s) for s in lines if s.startswith('DIAG ')]
mem=[fields(s) for s in lines if s.startswith('MEM ')]
summary={
    'speech_tested':False,'automatic_trial_human_verified':False,
    'selftest':[s for s in lines if s.startswith('POLICY_SELFTEST')],
    'modes':[s for s in lines if s.startswith('MODE ')],
    'trials':[s for s in lines if s.startswith(('TRIAL_BEGIN','TRIAL_RESULT'))],
    'events':[s for s in lines if s.startswith('EVENT ')],
    'summaries':[s for s in lines if s.startswith('EVENT_SUMMARY ')],
    'errors':[s for s in lines if s.startswith(('ERROR','HALTED'))],
    'diagnostics':diags,'memory':mem,
    'all_scores_printed':any(s.startswith('SCORES ') for s in lines),
}
summary['hardware_pass']= bool(diags and mem) and len(summary['selftest'])==1 and 'failures=0 PASS' in summary['selftest'][0] and \
    not summary['errors'] and len(summary['modes'])==2 and len(summary['trials'])==2 and summary['all_scores_printed'] and \
    all(m['arena_guards']=='PASS' and m['heap_integrity']=='PASS' for m in mem) and \
    all(int(d[k])==0 for d in diags for k in ('rx_overruns','read_errors','dropped_windows','epoch'))
(destination/'results.json').write_text(json.dumps(summary,indent=2)+'\n')
print(json.dumps(summary,indent=2))
print('Saved:',destination)
raise SystemExit(0 if summary['hardware_pass'] else 1)
