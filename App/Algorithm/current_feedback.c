#include "current_feedback.h"
#include "motor_config.h"
#include <stddef.h>

#define SETTLE_SAMPLES 2000U
#define CAL_SAMPLES    4096U

typedef struct {
    float offset_u, offset_v, offset_w;
    uint32_t sum_u, sum_v, sum_w;
    uint32_t settle_count, cal_count;
    volatile uint8_t ready;
} CurrentCalibration;

static CurrentCalibration calibration;
static CurrentFeedback current;
#if DRIVE_DIAGNOSTICS_ENABLE
static volatile uint32_t sample_sequence; /* Watch: consumed ADC frames, including calibration. */
#endif

void CurrentFeedback_Init(void)
{
    const CurrentCalibration empty = { .ready = 0U };
    const CurrentFeedback zero = { .ia = 0.0f };
    calibration = empty;
    current = zero;
#if DRIVE_DIAGNOSTICS_ENABLE
    sample_sequence = 0U;
#endif
}

uint8_t CurrentFeedback_IsReady(void)
{
    return calibration.ready;
}

static void CurrentFeedback_Calibrate(const CurrentRaw *raw)
{
    CurrentCalibration *c = &calibration;
    if (c->settle_count < SETTLE_SAMPLES)
    {
        c->settle_count++;
        return;
    }
    c->sum_u += raw->u;
    c->sum_v += raw->v;
    c->sum_w += raw->w;
    if (++c->cal_count == CAL_SAMPLES)
    {
        c->offset_u = (float)c->sum_u / (float)CAL_SAMPLES;
        c->offset_v = (float)c->sum_v / (float)CAL_SAMPLES;
        c->offset_w = (float)c->sum_w / (float)CAL_SAMPLES;
        c->ready = 1U;
    }
}

static float CurrentFeedback_Convert(uint16_t code, float offset)
{
    return ((float)code - offset) *
           (CURRENT_MONITOR_VREF_V / CURRENT_MONITOR_ADC_FULL_SCALE /
            CURRENT_MONITOR_SENSOR_SENS_V_PER_A);
}

static void CurrentFeedback_Reconstruct(const CurrentRaw *raw)
{
#if DRIVE_DIAGNOSTICS_ENABLE
    /* PA0 is noisy. Preserve its reading for diagnosis only. */
    current.ia_adc = CurrentFeedback_Convert(raw->u, calibration.offset_u) * CURRENT_MONITOR_IU_SIGN;
#endif
    current.ib = CurrentFeedback_Convert(raw->v, calibration.offset_v) * CURRENT_MONITOR_IV_SIGN;
    current.ic = CurrentFeedback_Convert(raw->w, calibration.offset_w) * CURRENT_MONITOR_IW_SIGN;
    current.ia = -(current.ib + current.ic);
}

const CurrentFeedback *CurrentFeedback_Process(const CurrentRaw *raw)
{
#if DRIVE_DIAGNOSTICS_ENABLE
    sample_sequence++;
#endif
    current.vbus = (float)raw->bus * CURRENT_MONITOR_VREF_V /
                   CURRENT_MONITOR_ADC_FULL_SCALE * CURRENT_MONITOR_BUS_DIVIDER_RATIO;
    if (!calibration.ready)
    {
        CurrentFeedback_Calibrate(raw);
        return NULL;
    }
    CurrentFeedback_Reconstruct(raw);
    return &current;
}
