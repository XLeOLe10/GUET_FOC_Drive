#ifndef CURRENT_RAW_H
#define CURRENT_RAW_H

#include <stdint.h>

/* One TIM1 iteration owns these 12-bit ADC codes. No calibration or scaling. */
typedef struct { uint16_t u, v, w, bus; } CurrentRaw;

#endif
