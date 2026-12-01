#include <Arduino.h>
#include <cmath>
#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_attr.h"

namespace {
constexpr uint32_t SAMPLE_RATE = 16000;
constexpr size_t BLOCK_FRAMES = 256;
i2s_chan_handle_t rx = nullptr;
// The I2S ISR must access internal RAM even while the flash cache is disabled.
DRAM_ATTR portMUX_TYPE overrunMux = portMUX_INITIALIZER_UNLOCKED;
DRAM_ATTR uint32_t overruns = 0; // All access protected by overrunMux.
bool ready = false;
int32_t raw[BLOCK_FRAMES * 2]; // Interleaved left/right 32-bit slots.
uint64_t total = 0;
uint32_t count = 0;
double squares = 0;
int32_t peak = 0;
uint32_t reportTime = 0;

bool IRAM_ATTR onOverflow(i2s_chan_handle_t, i2s_event_data_t *, void *) {
  portENTER_CRITICAL_ISR(&overrunMux);
  ++overruns;
  portEXIT_CRITICAL_ISR(&overrunMux);
  return false; // No task woken; never print from this ISR callback.
}

bool check(esp_err_t err, const char *operation) {
  if (err == ESP_OK) return true;
  Serial.printf("ERROR %s: %s (0x%x)\n", operation, esp_err_to_name(err), unsigned(err));
  return false;
}
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("\nINMP441 test: 16000 Hz, LEFT (L/R=GND), BCLK=18 WS=17 DIN=16");
  Serial.println("PCM16 levels: 0..32768, no added gain. dBFS: closer to 0 = louder.");
  i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  channel.dma_desc_num = 8;
  channel.dma_frame_num = BLOCK_FRAMES;
  if (!check(i2s_new_channel(&channel, nullptr, &rx), "allocate I2S RX")) return;
  i2s_std_config_t config = {};
  config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE);
  // Philips I2S: one-clock delay after WS. Two 32-bit slots guarantee
  // the microphone's required 64 BCLK cycles/frame (1.024 MHz).
  config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
  config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  config.gpio_cfg.bclk = GPIO_NUM_18;
  config.gpio_cfg.ws = GPIO_NUM_17;
  config.gpio_cfg.dout = I2S_GPIO_UNUSED;
  config.gpio_cfg.din = GPIO_NUM_16;
  if (!check(i2s_channel_init_std_mode(rx, &config), "configure I2S")) return;
  i2s_event_callbacks_t callbacks = {};
  callbacks.on_recv_q_ovf = onOverflow;
  if (!check(i2s_channel_register_event_callback(rx, &callbacks, nullptr), "register overflow callback")) return;
  if (!check(i2s_channel_enable(rx), "enable I2S")) return;
  ready = true;
  reportTime = millis();
  Serial.println("Ready. Compare quiet room, speech, then a clap.");
}

void loop() {
  if (!ready) {
    Serial.println("Microphone initialization failed; fix reported error and reset.");
    delay(2000);
    return;
  }
  size_t bytes = 0;
  esp_err_t err = i2s_channel_read(rx, raw, sizeof(raw), &bytes, 1000);
  check(err, "I2S read (timeout means capture stalled)");
  if (bytes % (2 * sizeof(int32_t)) != 0)
    Serial.printf("ERROR: incomplete stereo frame (%u bytes)\n", unsigned(bytes));
  const size_t frames = bytes / (2 * sizeof(int32_t));
  for (size_t i = 0; i < frames; ++i) {
    // Signed 24-bit microphone data occupies bits 31..8. Arithmetic shift
    // discards 8 padding bits and 8 low sample bits to produce signed PCM16.
    const int32_t pcm = raw[2 * i] >> 16; // Left only; right slot is undriven.
    squares += double(pcm) * pcm;
    const int32_t magnitude = pcm < 0 ? -pcm : pcm;
    if (magnitude > peak) peak = magnitude;
  }
  count += frames;
  total += frames;
  portENTER_CRITICAL(&overrunMux);
  const uint32_t lost = overruns;
  overruns = 0;
  portEXIT_CRITICAL(&overrunMux);
  if (lost) Serial.printf("ERROR: RX buffer overrun x%lu; audio lost\n", (unsigned long)lost);
  const uint32_t now = millis();
  if (now - reportTime >= 400) {
    const double rms = count ? sqrt(squares / count) : 0;
    const double db = rms > 0 ? 20.0 * log10(rms / 32768.0) : -INFINITY;
    char bar[21];
    // Logarithmic RMS meter spanning -80 to 0 dBFS.
    const int filled = constrain(int((db > -80 ? db + 80 : 0) / 4), 0, 20);
    for (int i = 0; i < 20; ++i) bar[i] = i < filled ? '#' : '.';
    bar[20] = '\0';
    Serial.printf("n=%lu total=%llu rate=%.0f/s RMS=%7.1f Peak=%5ld dBFS=%6.1f [%s]%s\n",
                  (unsigned long)count, (unsigned long long)total,
                  count * 1000.0 / (now - reportTime), rms, (long)peak, db, bar,
                  count == 0 ? " NO AUDIO" : peak == 0 ? " ALL ZERO: check wiring/channel" :
                  peak >= 32760 ? " NEAR CLIPPING" : "");
    count = 0;
    squares = 0;
    peak = 0;
    reportTime = now;
  }
}
