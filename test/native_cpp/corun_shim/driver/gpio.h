// corun_shim/driver/gpio.h -- the one GPIO read totalizer.h makes (confirmed-state
// counting, off in this harness: the PCNT shim does the counting).
#pragma once
typedef int gpio_num_t;
inline int gpio_get_level(gpio_num_t) { return 0; }
