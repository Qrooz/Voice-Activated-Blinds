"""Check startup/status/stop/invalid input only. NEVER sends a movement command."""
import argparse
import json
from pathlib import Path
import time
import serial

parser=argparse.ArgumentParser()
parser.add_argument('--port',default='COM5')
args=parser.parse_args()
destination=Path(__file__).resolve().parents[1]/'model_analysis/motor_test'
destination.mkdir(parents=True,exist_ok=True)
# Deliberately fixed whitelist: no forward/reverse commands, even with VM off.
schedule=[(2,b'h\n'),(3,b's\n'),(4,b'x\n'),(5,b'h\n')]
assert all(command in (b'h\n',b's\n',b'x\n') for _,command in schedule)
sent=[]; data=bytearray()
port=serial.Serial()
port.port,port.baudrate,port.timeout=args.port,115200,0.1
port.dtr=False; port.rts=False
try:
    port.open(); port.rts=True; time.sleep(0.15); port.rts=False
    started=time.monotonic()
    while time.monotonic()-started<7:
        if schedule and time.monotonic()-started>=schedule[0][0]:
            command=schedule.pop(0)[1]; sent.append(command.decode().strip()); port.write(command)
        data.extend(port.read(4096))
finally:
    port.close()
text=data.decode('utf-8',errors='replace')
(destination/'stopped_serial.log').write_text(text,encoding='utf-8')
states=[s for s in text.splitlines() if s.startswith('STATE ')]
passed='READY: motor stopped' in text and 'STOP reason=startup' in text and bool(states) and \
    all('STATE STOPPED ready=yes GPIO12=0 GPIO13=0' == state for state in states) and \
    'START direction=' not in text and 'ERROR ' not in text and 'STOP reason=manual_s' in text and \
    'STOP reason=invalid_serial_input' in text
result={'commands_sent':sent,'movement_commands_sent':False,'stopped_state_pass':passed,
        'motor_rotation_tested':False,'runtime_cutoff_with_motor_tested':False,'sleep_pullup_verified':False,
        'states':states}
(destination/'stopped_results.json').write_text(json.dumps(result,indent=2)+'\n')
print(text.encode('ascii',errors='replace').decode())
print(json.dumps(result,indent=2))
raise SystemExit(0 if passed else 1)
