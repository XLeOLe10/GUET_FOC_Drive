#ifndef FOC_METHOD_H
#define FOC_METHOD_H

#include "foc_types.h"

void FOC_ResetCurrentPI(FOC_Handle *f);
void FOC_ResetSpeedPI(FOC_Handle *f);
void FOC_SetRotor(FOC_Handle *f, float angle, float rpm, uint8_t valid);

/* OpenFOC only in TIM1 with exclusive, non-null f. Borrow finite signed
 * U/V currents [A] for this call. Write f->feedback using this tick's
 * electrical angle. NULL only clears current_valid. No retained pointer,
 * return value or hardware access. */
void FOC_TransformCurrent(FOC_Handle *f, const FOC_PhaseCurrent *sample);

void FOC_BeginAlignment(FOC_Handle *f);
/* OpenFOC in TIM1 with exclusive, non-null f. Finish accepts only valid
 * feedback and enabled alignment, committing an
 * electrical offset in radians on success (1), no change on failure (0).
 * No command, synchronization or hardware operations here. */
uint8_t FOC_FinishAlignment(FOC_Handle *f);
void FOC_RampSpeed(FOC_Handle *f, float target_rpm);
void FOC_RunSpeedLoop(FOC_Handle *f);
void FOC_CalculateDuty(FOC_Handle *f, uint8_t align);

#endif
