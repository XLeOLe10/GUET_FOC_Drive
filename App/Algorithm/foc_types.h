#ifndef FOC_TYPES_H
#define FOC_TYPES_H

#include <stdint.h>
#include "foc_pi.h"
#include "drive_diagnostics.h"

typedef enum {
    FOC_CONTROL_CURRENT_LOOP,
    FOC_CONTROL_SPEED_CURRENT_LOOP,
    FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST
} FOC_ControlState;

typedef struct { float speed_rpm, iq_limit_a; } FOC_Command;
typedef struct { float ia, ib; } FOC_PhaseCurrent; /* U, V [A] for this tick */
typedef struct { float speed_rpm, id_a, iq_a, uq_ff; } FOC_Reference;
typedef struct { float ud, uq; } FOC_DqVoltage;
typedef struct { float u, v, w; } FOC_PhaseDuty;
typedef struct { FOC_PI d, q, speed; } FOC_Controllers;

typedef struct {
    float resolver_angle_rad, speed_rpm;
    float alpha_a, beta_a, id_a, iq_a;
    float sample_angle, sine, cosine;
    uint8_t motion_valid, current_valid;
} FOC_Feedback;

typedef struct {
    float align_u, voltage_limit, integral_limit;
    float angle_direction, speed_direction, theta_offset_rad;
    uint8_t auto_calibrate_offset;
} FOC_Config;

typedef struct {
    FOC_ControlState mode;
    float theta_e, open_loop_theta_e, ramped_speed_ref_rpm;
} FOC_Runtime;

typedef struct {
    float test_iq_a, test_uq_ff, current_limit_a;
    float test_speed_rpm, test_pole_pairs, open_loop_uq;
    float electrical_rpm, last_speed_rpm, estimate_raw, estimate;
    uint16_t stable_ms;
    uint8_t valid;
} FOC_Identify;

#if DRIVE_DIAGNOSTICS_ENABLE
typedef struct {
    float speed_target_rpm, iq_limit_a;
    FOC_ControlState mode_request;
    int8_t speed_step;
    uint8_t run_request, aligning;
} FOC_Debug;
#endif

/* Single writer after init: TIM1. Debug fields never grant permission. */
typedef struct {
    FOC_Command command;
    FOC_Reference reference;
    FOC_Feedback feedback;
    FOC_Runtime runtime;
    volatile FOC_Config config;
    volatile FOC_Controllers control;
    FOC_PhaseDuty output;
    FOC_Identify identify;
#if DRIVE_DIAGNOSTICS_ENABLE
    volatile FOC_Debug debug;
#endif
} FOC_Handle;

#endif
