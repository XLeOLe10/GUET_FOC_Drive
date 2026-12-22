#ifndef CURRENT_FEEDBACK_H
#define CURRENT_FEEDBACK_H

#include <stdint.h>

typedef struct { uint16_t u, v, w, bus; } CurrentRaw;
typedef struct { float ia, ib, ic, ia_adc, vbus; } CurrentFeedback;

void CurrentFeedback_Init(void);
uint8_t CurrentFeedback_IsReady(void);
/* TIM1, one fresh frame. NULL through the last offset sample. */
const CurrentFeedback *CurrentFeedback_Process(const CurrentRaw *raw);

#endif
