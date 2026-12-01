// HOST ONLY: actual controller with simulated clocks/registers. No serial port.
#include "mock.h"
#include "../../src/voice_motor.cpp"
#define KWS_VOICE_MOTOR 1
#include "../../src/command_ui.cpp"
#include <cassert>
#include <iostream>
#include <limits>
#ifdef _WIN32
#include <windows.h>
#endif
#undef assert
#define assert(expr) do { if(!(expr)) { std::fprintf(stderr,"CHECK FAILED line %d: %s (position=%.5f state=%d pending=%d)\n",__LINE__,#expr,double(position),int(state),int(pending)); std::exit(1); } } while(0)
unsigned runCommandEventTests();
void expectPosition(float expected){assert(std::fabs(position-expected)<0.002f);}
void stopped(){assert(levels[12]==0 && levels[13]==0 && !voiceMotorBusy());}
void poll(){voiceMotorPoll(true);}
void prepare(float pos){
 poll();assert(voiceMotorCalibrate(pos));voiceMotorTestMode(true);advance(300000);poll();
 voiceMotorArm();assert(voiceMotorArmed());
}
void up(){voiceMotorManual(Command::Up);}
void down(){voiceMotorManual(Command::Down);}
void halt(){voiceMotorManual(Command::Stop);}
void serialCommand(const char *text){bool verbose=false;Serial.input+=text;while(Serial.available())commandUiPoll(verbose);}
int main(){
#ifdef _WIN32
 SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
 assert(runCommandEventTests()==0);
 assert(voiceMotorEarlyInit());assert(voiceMotorBegin());poll();stopped();assert(!calibrated && !armed);
 voiceMotorArm();assert(!armed);voiceMotorTestMode(true);up();stopped();
 // 1. Full up: endpoint interrupt stops without foreground/model polling.
 prepare(0);voiceMotorManual(Command::None);stopped();up();assert(levels[12]==1);advance(3999999);assert(levels[12]==1);
 advance(1);assert(levels[12]==0 && levels[13]==0);poll();stopped();expectPosition(100);assert(armed && calibrated);
 // 2. Full down, same autonomous cutoff.
 prepare(100);down();advance(4000000);poll();stopped();expectPosition(0);
 // 3,4. Partial UP/STOP/resume: stopped time is excluded.
 prepare(0);up();advance(1000000);halt();stopped();expectPosition(25);
 advance(1700000);poll();expectPosition(25);up();auto original=endpointTimer->alarmAt;
 assert(original-uint64_t(clockUs)==3000000);advance(3000000);poll();expectPosition(100);stopped();
 // 5. Partial DOWN then resume from retained estimate.
 prepare(100);down();advance(1500000);halt();expectPosition(62.5f);stopped();
 advance(1000000);poll();expectPosition(62.5f);down();advance(2500000);poll();expectPosition(0);stopped();
 // 6. Reversal updates position, excludes pause, recomputes remaining distance.
 prepare(0);up();advance(1000000);down();expectPosition(25);assert(pending==State::Down && levels[12]==0 && levels[13]==0);
 advance(199999);poll();expectPosition(25);assert(levels[13]==0);
 advance(1);poll();assert(levels[13]==1);expectPosition(25);assert(endpointTimer->alarmAt-uint64_t(clockUs)==1000000);
 advance(1000000);poll();expectPosition(0);stopped();
 // STOP during reversal cancels the pending drive permanently.
 prepare(0);up();advance(1000000);down();advance(100000);halt();expectPosition(25);
 advance(3000000);poll();expectPosition(25);stopped();
 // 7. Repeats neither renew hardware alarms nor restart position integration.
 prepare(0);up();original=endpointTimer->alarmAt;const auto safetyOriginal=safetyTimer->alarmAt;
 advance(1000000);up();assert(endpointTimer->alarmAt==original && safetyTimer->alarmAt==safetyOriginal);
 down();const auto reverseOriginal=reverseAtUs;down();assert(reverseAtUs==reverseOriginal);
 advance(200000);poll();original=endpointTimer->alarmAt;advance(200000);down();assert(endpointTimer->alarmAt==original);
 advance(800000);poll();expectPosition(0);stopped();
 // 8. At endpoints: no HIGH pulse and no alarm installed.
 prepare(0);down();stopped();assert(!endpointTimer->enabled && !safetyTimer->enabled);
 prepare(100);up();stopped();assert(!endpointTimer->enabled && !safetyTimer->enabled);
 // 9. Emergency stop retains estimate but disarms; calibration stops/disarms.
 prepare(0);up();advance(500000);voiceMotorStop("manual_emergency",true);expectPosition(12.5f);stopped();assert(!armed);
 up();stopped();assert(voiceMotorCalibrate(40));expectPosition(40);assert(!armed);
 assert(!voiceMotorCalibrate(std::numeric_limits<float>::quiet_NaN()));assert(!voiceMotorCalibrate(101));assert(!armed);
 // Independent safety timer works even with failed endpoint delivery and no poll.
 prepare(0);up();endpointTimer->enabled=false;advance(6000000);stopped();poll();assert(!armed && !calibrated && timeouts>0);
 voiceMotorArm();assert(!armed);
 // Foreground backup if BOTH interrupts fail to arrive.
 prepare(0);up();endpointTimer->enabled=false;safetyTimer->enabled=false;
 clockUs+=6000001;poll();stopped();assert(!calibrated && !armed);
 // Separate direction calibration and fractional remaining-time conversion.
 prepare(50);assert(voiceMotorTravel(true,3000));assert(voiceMotorTravel(false,5000));voiceMotorArm();up();
 advance(750000);halt();expectPosition(75);advance(300000);down();advance(1250000);halt();expectPosition(50);
 // Configuration while active first accounts old speed, then stops/disarms.
 voiceMotorArm();advance(300000);up();advance(300000);assert(voiceMotorTravel(true,4000));expectPosition(60);stopped();assert(!armed);
 assert(!voiceMotorTravel(false,6000));assert(!voiceMotorTravel(false,0));
 // Fault captures exact stop timestamp and invalidates calibration.
 prepare(0);up();advance(500000);voiceMotorCaptureFaultISR();advance(800000);poll();expectPosition(12.5f);stopped();assert(!calibrated && !armed);
 prepare(0);up();advance(500000);voiceMotorFault("inference");expectPosition(12.5f);stopped();assert(!calibrated && !armed);
 // Test mode rejects voice movement but keeps voice STOP priority.
 prepare(0);advance(1200001);voiceMotorCommand(Command::Up,.99f,clockUs);stopped();up();
 advance(500000);voiceMotorCommand(Command::Stop,.99f,0);stopped();expectPosition(12.5f);
 // Voice mode retains freshness, confirmation policy outside controller.
 voiceMotorTestMode(false);voiceMotorArm();voiceMotorCommand(Command::Up,.99f,clockUs);stopped();
 advance(1200001);voiceMotorCommand(Command::Up,.99f,clockUs);assert(levels[12]==1);
 advance(100000);voiceMotorCommand(Command::Stop,.99f,0);stopped();assert(armed);
 // Stale alarm callback cannot cut a new segment or falsely declare an endpoint.
 prepare(0);up();gptimer_alarm_event_data_t stale;stale.alarm_value=endpointTicks-1;
 endpointISR(endpointTimer,&stale,nullptr);assert(levels[12]==1);halt();
 // Actual Serial parser, including calibration validation and emergency byte.
 prepare(0);serialCommand("cal bottom\n");assert(calibrated && !armed);expectPosition(0);
 serialCommand("arm\n");serialCommand("motor up\n");assert(levels[12]==1);
 advance(100000);serialCommand("!");stopped();assert(!armed);expectPosition(2.5f);
 serialCommand("cal top\n");expectPosition(100);assert(!armed);
 serialCommand("cal 50\n");expectPosition(50);serialCommand("cal 10 junk\n");expectPosition(50);assert(!armed);
 serialCommand("cal nan\n");expectPosition(50);assert(!armed);
 serialCommand("travel up 3500\n");assert(upTravelMs==3500 && !armed);
 serialCommand("travel up -10\n");assert(upTravelMs==3500);
 serialCommand("motor voice\n");serialCommand("arm\n");serialCommand("motor up\n");stopped();
 serialCommand("motor test\n");serialCommand("trial silence 2000\n");serialCommand("arm\n");assert(!armed);
 serialCommand("motor stop\n");stopped();serialCommand("cancel\n");serialCommand("arm\n");assert(armed);
 serialCommand("s\n");stopped();assert(!armed);
 // Timer installation error fails closed before any HIGH; reset required.
 prepare(0);failNextAlarm=true;up();stopped();assert(!armed && !initialized && !calibrated);
 voiceMotorArm();assert(!armed);
 // STOP detector override still retains score/global-winner safeguards.
 CommandDetector detector;float scores[12]={};scores[7]=.95f;
 assert(detector.update(scores,1000,16000,0).event==Command::Stop);
 assert(detector.update(scores,1200,19200,0).event==Command::None);
 assert(detector.update(scores,1400,22400,0,true).event==Command::Stop);
 scores[7]=.84f;assert(detector.update(scores,1600,25600,0,true).event==Command::None);
 scores[7]=.9f;scores[1]=.95f;assert(detector.update(scores,1800,28800,0,true).event==Command::None);
 std::cout<<"PASS: all nine requested position scenarios plus independent/foreground cutoffs, asymmetric calibration, fault timing, STOP override, serial/voice isolation, stale IRQ and failed timer installation. Ten original command-policy cases PASS. HOST ONLY; no hardware movement.\n";
}
