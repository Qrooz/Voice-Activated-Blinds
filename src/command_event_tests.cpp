#include "command_events.h"

namespace {
struct Feed {
  CommandDetector detector;
  uint64_t now = 1000, sample = 16000;
  uint32_t epoch = 0;
  CommandDecision step(int index, float confidence = 0.95f, unsigned elapsed = 200) {
    float scores[12] = {};
    scores[index] = confidence;
    scores[index == 11 ? 10 : 11] = 1-confidence;
    auto result = detector.update(scores, now, sample, epoch);
    now += elapsed; sample += 3200;
    return result;
  }
};
}

unsigned runCommandEventTests() {
  unsigned failures = 0;
  { Feed f; // Two windows, then no periodic repeat for a sustained command.
    if (f.step(8).event != Command::None || f.step(8).event != Command::Up) ++failures;
    for (int i=0;i<30;++i) if(f.step(8).event != Command::None) ++failures;
  }
  { Feed f; // up -> stop has no global cooldown; repeated stop is suppressed.
    f.step(8); f.step(8);
    if(f.step(7).event != Command::Stop || f.step(7).event != Command::None) ++failures;
  }
  { Feed f; // STOP interrupts an unconfirmed movement candidate.
    f.step(0);
    if(f.step(7).event != Command::Stop || f.step(0).event != Command::None || f.step(0).event != Command::Down) ++failures;
  }
  { Feed f; // An older STOP latch cannot block stopping a new movement.
    if(f.step(7).event != Command::Stop || f.step(8).event != Command::None ||
       f.step(8).event != Command::Up || f.step(7).event != Command::Stop) ++failures;
  }
  { Feed f; // Background rearm needs two matching background-category windows.
    f.step(8); f.step(8); f.step(11);
    if(f.step(8).event != Command::None) ++failures;
    f.step(10); auto rearmed=f.step(11);
    if(!(rearmed.backgroundRearmed & 1) || f.step(8).event != Command::None || f.step(8).event != Command::Up) ++failures;
  }
  { Feed f; // Non-background quiet interval allows fallback rearm.
    f.step(0); f.step(0); bool rearmed=false;
    for(int i=0;i<15;++i) rearmed |= (f.step(2).fallbackRearmed & 2) != 0;
    if(!rearmed || f.step(0).event != Command::None || f.step(0).event != Command::Down) ++failures;
  }
  { Feed f; // Neither a below-threshold prediction nor a gap confirms movement.
    f.step(8); f.step(8,0.50f);
    if(f.step(8).event != Command::None) ++failures;
    f.sample += 3200;
    if(f.step(8).event != Command::None || f.step(8).event != Command::Up) ++failures;
  }
  { Feed f; // Epoch changes reset confirmation and never unlock a held command.
    f.step(8); ++f.epoch;
    if(f.step(8).event != Command::None || f.step(8).event != Command::Up) ++failures;
    ++f.epoch;
    if(f.step(8).event != Command::None) ++failures;
  }
  { Feed f; // Fallback disabled: only explicit background can rearm.
    f.detector.config.fallbackMs=0; f.step(7);
    for(int i=0;i<20;++i) f.step(2);
    if(f.step(7).event != Command::None) ++failures;
  }
  { Feed f; // A target must win globally, even with a low configured threshold.
    f.detector.config.upThreshold=0.30f;
    float scores[12]={}; scores[8]=0.4f; scores[2]=0.6f;
    if(f.detector.update(scores,1000,16000,0).event != Command::None ||
       f.detector.update(scores,1200,19200,0).event != Command::None) ++failures;
  }
  return failures;
}
