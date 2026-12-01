"""Guided labeled trials. UART text recording only; all inference is on the ESP32."""
import argparse
from collections import Counter
import csv
from datetime import datetime, timezone
from pathlib import Path
import queue
import random
import re
import threading
import time
import serial

def fields(line):
    return dict(re.findall(r'(\w+)=([^\s]+)',line))

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port',default='COM5')
    parser.add_argument('--repetitions',type=int,default=10)
    parser.add_argument('--negative-trials',type=int,default=3,help='Each of silence and unrelated speech')
    parser.add_argument('--seed',type=int,default=3)
    args=parser.parse_args()
    if not 1<=args.repetitions<=100 or not 1<=args.negative_trials<=100:
        parser.error('trial counts must be 1..100')
    root=Path(__file__).resolve().parents[1]
    stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    destination=root/'model_analysis/command_kws'/stamp
    destination.mkdir(parents=True,exist_ok=True)
    port=serial.Serial()
    port.port,port.baudrate,port.timeout=args.port,115200,0.1
    port.dtr=False; port.rts=False
    lines=queue.Queue()
    stopped=threading.Event()
    rows=[]
    def reader(log):
        pending=bytearray()
        try:
            while not stopped.is_set():
                pending.extend(port.read(4096))
                while b'\n' in pending:
                    part,_,pending=pending.partition(b'\n')
                    line=part.decode('utf-8',errors='replace').strip()
                    log.write(line+'\n'); log.flush()
                    if line: lines.put(line)
        except Exception as error:
            lines.put('HOST_SERIAL_ERROR '+repr(error))
    schedule=[word for word in ('up','down','stop') for _ in range(args.repetitions)]
    schedule+=['silence']*args.negative_trials+['speech']*args.negative_trials
    random.Random(args.seed).shuffle(schedule)
    columns=['trial','expected','outcome','correct_events','wrong_events','duplicate_events',
             'cue_to_correct_ms','speech_onset_latency_ms','human_confirmed_action','duration_ms','config']
    port.open()
    thread=None
    try:
        with (destination/'serial.log').open('w',encoding='utf-8') as log, (destination/'trials.csv').open('w',newline='',encoding='utf-8') as csvfile:
            thread=threading.Thread(target=reader,args=(log,),daemon=True); thread.start()
            writer=csv.DictWriter(csvfile,fieldnames=columns); writer.writeheader(); csvfile.flush()
            port.write(b'c\nconfig\n')
            print('Close other Serial Monitors. Keep the microphone at a fixed distance.')
            print('For speech trials use unrelated words, avoiding up/down/stop. For silence, stay quiet.')
            print('Wait for the SPEAK cue. One utterance per command trial. Latency from cue includes your reaction time.')
            print('CSV:',destination/'trials.csv')
            config=''
            for number,label in enumerate(schedule,1):
                input(f'\nTrial {number}/{len(schedule)}: {label}. Press Enter when ready (Ctrl+C stops safely). ')
                time.sleep(2) # Capture/inference continues; separate utterances without rearming artificially.
                while True:
                    try:
                        old=lines.get_nowait()
                        if old.startswith('CONFIG '): config=old
                    except queue.Empty: break
                duration=10000 if label in ('silence','speech') else 6000
                port.write(f'trial {label} {duration}\n'.encode())
                deadline=time.monotonic()+duration/1000+10
                result=None
                while time.monotonic()<deadline:
                    try: line=lines.get(timeout=0.25)
                    except queue.Empty: continue
                    if line.startswith('CONFIG '): config=line
                    if line.startswith('TRIAL_BEGIN '): print('SPEAK / BEGIN NOW:',label)
                    elif line.startswith(('EVENT ','STATE ')): print(line)
                    elif line.startswith(('ERROR','HALTED','HOST_SERIAL_ERROR')): raise RuntimeError(line)
                    elif line.startswith('TRIAL_RESULT '): result=fields(line); print(line); break
                if result is None: raise RuntimeError('No TRIAL_RESULT: check firmware/serial link; do not count as a speech miss.')
                delivered=input('Did you perform the requested action correctly? [Y/n] ').strip().lower() not in ('n','no')
                row={key:result.get(key,'') for key in columns}
                row.update(trial=number,expected=label,human_confirmed_action=str(delivered).lower(),config=config)
                writer.writerow(row); csvfile.flush(); rows.append(row)
    finally:
        stopped.set()
        if thread: thread.join(timeout=2)
        port.close()
    valid=[r for r in rows if r['human_confirmed_action']=='true' and r['outcome']!='cancelled']
    for word in ('up','down','stop'):
        group=[r for r in valid if r['expected']==word]
        hits=sum(int(r['correct_events'])>0 for r in group)
        print(word, f'hit trials={hits}/{len(group)}', 'outcomes=',dict(Counter(r['outcome'] for r in group)))
    negative=[r for r in valid if r['expected'] in ('silence','speech')]
    print('Negative-trial confirmed false events:',sum(int(r['wrong_events']) for r in negative),
          'over',sum(int(r['duration_ms']) for r in negative)/1000,'seconds')
    print('Saved:',destination,'No acoustic speech-onset latency was measured.')

if __name__=='__main__':
    main()
