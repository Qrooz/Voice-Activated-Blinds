#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <cstring>
#include <cstdlib>
#define IRAM_ATTR
#define DRAM_ATTR
#define portMUX_INITIALIZER_UNLOCKED 0
using portMUX_TYPE=int;
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define portENTER_CRITICAL_ISR(x) ((void)(x))
#define portEXIT_CRITICAL_ISR(x) ((void)(x))
using esp_err_t=int;
constexpr int ESP_OK=0,GPIO_NUM_12=12,GPIO_NUM_13=13;
using gpio_num_t=int;
constexpr int GPIO_MODE_INPUT_OUTPUT=1,GPIO_PULLDOWN_ENABLE=1,GPIO_INTR_DISABLE=0;
constexpr int GPTIMER_CLK_SRC_DEFAULT=0,GPTIMER_COUNT_UP=0;
struct gpio_config_t { uint64_t pin_bit_mask; int mode,pull_down_en,intr_type; };
struct gptimer_config_t {int clk_src,direction,resolution_hz;};
struct gptimer_alarm_event_data_t {uint64_t count_value=0,alarm_value=0;};
struct gptimer_alarm_config_t {uint64_t alarm_count=0; struct {bool auto_reload_on_alarm=false;} flags;};
struct FakeTimer;
using gptimer_handle_t=FakeTimer*;
using gptimer_alarm_cb_t=bool (*)(gptimer_handle_t,const gptimer_alarm_event_data_t*,void*);
struct gptimer_event_callbacks_t {gptimer_alarm_cb_t on_alarm=nullptr;};
struct FakeTimer {uint64_t alarmAt=0;bool enabled=false;gptimer_event_callbacks_t callback;};
inline FakeTimer timers[64];inline size_t timerCount=0;
inline int64_t clockUs=10000000;
inline int levels[64]={};inline int GPIO=0;
inline bool failNextAlarm=false;
inline int64_t esp_timer_get_time(){return clockUs;}
inline void gpio_ll_set_level(int*,int pin,int level){levels[pin]=level;if(levels[12] && levels[13]) std::abort();}
inline int gpio_set_level(int pin,int level){levels[pin]=level;return 0;}
inline int gpio_get_level(int pin){return levels[pin];}
inline int gpio_config(const gpio_config_t*){return 0;}
inline const char *esp_err_to_name(int){return "mock";}
inline int gptimer_new_timer(const gptimer_config_t*,gptimer_handle_t* timer){*timer=&timers[timerCount++];return 0;}
inline int gptimer_register_event_callbacks(gptimer_handle_t timer,const gptimer_event_callbacks_t* cb,void*){timer->callback=*cb;return 0;}
inline int gptimer_enable(gptimer_handle_t){return 0;}
inline int gptimer_start(gptimer_handle_t){return 0;}
inline int gptimer_get_raw_count(gptimer_handle_t,uint64_t* value){*value=clockUs;return 0;}
inline int gptimer_set_alarm_action(gptimer_handle_t timer,const gptimer_alarm_config_t* alarm){
 if(alarm && failNextAlarm){failNextAlarm=false;return 1;}
 timer->enabled=alarm;if(alarm)timer->alarmAt=alarm->alarm_count;return 0;
}
inline void advance(int64_t us){
 const uint64_t target=uint64_t(clockUs+us);
 for(;;){
  FakeTimer* next=nullptr;
  for(size_t i=0;i<timerCount;++i)if(timers[i].enabled && timers[i].alarmAt<=target && (!next || timers[i].alarmAt<next->alarmAt))next=&timers[i];
  if(!next)break;
  clockUs=next->alarmAt;next->enabled=false;
  gptimer_alarm_event_data_t data;data.count_value=clockUs;data.alarm_value=next->alarmAt;
  next->callback.on_alarm(next,&data,nullptr);
 }
 clockUs=target;
}
struct MockSerial {
 std::string log,input;
 int available(){return int(input.size());}
 int read(){const int c=static_cast<unsigned char>(input[0]);input.erase(0,1);return c;}
 void print(const char* text){log+=text;}
 void println(const char* text){log+=text;log+='\n';}
 void write(const uint8_t* data,size_t length){log.append((const char*)data,length);}
};
inline MockSerial Serial;

