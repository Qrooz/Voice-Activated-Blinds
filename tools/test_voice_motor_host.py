"""Compile actual motor controller against fake GPIO/timer APIs. No serial access."""
from pathlib import Path
import shutil,subprocess,tempfile
root=Path(__file__).resolve().parents[1]
compiler=shutil.which('g++')
if not compiler: raise SystemExit('Install g++ to run host-only safety tests')
with tempfile.TemporaryDirectory(prefix='voice_motor_host_') as tmp:
    tmp=Path(tmp)
    for header in ['Arduino.h','esp_attr.h','esp_timer.h','driver/gpio.h','driver/gptimer.h','hal/gpio_ll.h','soc/gpio_struct.h']:
        file=tmp/header; file.parent.mkdir(parents=True,exist_ok=True);file.write_text('#include "mock.h"\n')
    exe=tmp/'motor_tests.exe'
    subprocess.run([compiler,'-std=c++17','-Wall','-Wextra','-Werror','-I'+str(tmp),'-I'+str(root/'tests/voice_motor'),'-I'+str(root/'include'),str(root/'tests/voice_motor/host_test.cpp'),str(root/'src/command_events.cpp'),str(root/'src/command_event_tests.cpp'),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
