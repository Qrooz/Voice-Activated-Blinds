"""Reset and benchmark ONLY while disarmed. Never sends arm or movement requests."""
import argparse,json,re,time
from pathlib import Path
import serial
parser=argparse.ArgumentParser();parser.add_argument('--port',default='COM5');parser.add_argument('--seconds',type=int,default=45)
args=parser.parse_args()
root=Path(__file__).resolve().parents[1];dest=root/'model_analysis/voice_motor';dest.mkdir(parents=True,exist_ok=True)
schedule=[(3,b'config\n'),(4,b'stats\n'),(5,b'v\n'),(17,b'c\n'),(20,b's\n'),(23,b'!\n'),(27,b'stats\n'),(40,b'stats\n')]
assert all(command in (b'config\n',b'stats\n',b'v\n',b'c\n',b's\n',b'!\n') for _,command in schedule)
port=serial.Serial();port.port=args.port;port.baudrate=115200;port.timeout=.1;port.dtr=False;port.rts=False
data=bytearray();sent=[]
try:
 port.open();port.rts=True;time.sleep(.15);port.rts=False
 start=time.monotonic()
 while time.monotonic()-start<args.seconds:
  if schedule and time.monotonic()-start>=schedule[0][0]:
   command=schedule.pop(0)[1];port.write(command);sent.append(command.decode().strip())
  data.extend(port.read(8192))
finally:port.close()
text=data.decode('utf-8',errors='replace');(dest/'disarmed_serial.log').write_text(text,encoding='utf-8')
states=[line for line in text.splitlines() if line.startswith('MOTOR_STATE ')]
diags=[line for line in text.splitlines() if line.startswith('DIAG ')]
mem=[line for line in text.splitlines() if line.startswith('MEM ')]
summaries=[line for line in text.splitlines() if line.startswith('EVENT_SUMMARY ')]
number=lambda field,line:float(re.search(r'\b'+field+r'=([0-9.]+)',line)[1])
passed=bool(states and diags and mem and summaries) and 'READY capture_core=' in text and 'POLICY_SELFTEST cases=10 failures=0 PASS' in text and all(all(token in line for token in ['state=STOPPED ', 'calibrated=0 ', 'armed=0 ', 'episode=0 ', 'GPIO12=0 GPIO13=0']) for line in states) and 'MOTOR START ' not in text and 'MOTOR ARM timestamp' not in text and all(number(key,line)==0 for line in diags for key in ['rx_overruns','read_errors','malformed','dropped_windows']) and all('arena_guards=PASS heap_integrity=PASS' in line for line in mem) and 'ERROR' not in text and 'reason=manual_serial' in text and 'reason=manual_bang' in text
kws=[line for line in text.splitlines() if line.startswith('KWS ')]
result={'passed':passed,'port':args.port,'duration_s':args.seconds,'commands_sent':sent,'arm_or_movement_commands_sent':False,'powered_movement_tested':False,'motor_noise_tested':False,'last_diagnostics':diags[-1] if diags else None,'last_memory':mem[-1] if mem else None,'last_summary':summaries[-1] if summaries else None,'states':states,'verbose_windows':len(kws)}
if kws:
 for key in ['prep_ms','invoke_ms','total_ms']:
  values=[number(key,line) for line in kws];result[key]={'mean':sum(values)/len(values),'max':max(values)}
(dest/'disarmed_results.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps(result,indent=2));raise SystemExit(0 if passed else 1)
