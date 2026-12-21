// corun_shim/esp_timer.h -- the 1 ms sampler totalizer.h starts for
// confirmed-state counting, which this harness leaves off: the timer never fires.
#pragma once
#include <stdint.h>
#define ESP_OK 0
typedef void* esp_timer_handle_t;
struct esp_timer_create_args_t {
  void (*callback)(void*);
  void* arg;
  const char* name;
};
inline int64_t esp_timer_get_time() { return 0; }
inline int esp_timer_create(const esp_timer_create_args_t*, esp_timer_handle_t* h) {
  *h = nullptr;
  return ESP_OK;
}
inline int esp_timer_start_periodic(esp_timer_handle_t, uint64_t) { return ESP_OK; }
inline int esp_timer_stop(esp_timer_handle_t) { return ESP_OK; }
// FreeRTOS critical sections, one thread here.
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) (void)(m)
#define portEXIT_CRITICAL(m) (void)(m)
