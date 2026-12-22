#ifndef MOTOR_CONFIG_H
#define MOTOR_CONFIG_H

/* Existing commissioning values. Confirm pole counts and polarity on the
 * actual motor/resolver pair. These constants never grant output permission. */
#define MOTOR_POLE_PAIRS                   4.0f
#define RESOLVER_POLE_PAIRS                4.0f
#define FOC_POLE_PAIR_RATIO                (MOTOR_POLE_PAIRS / RESOLVER_POLE_PAIRS)
#define MOTOR_ANGLE_DIRECTION              (-1.0f)
#define MOTOR_SPEED_DIRECTION              (-1.0f)
#define MOTOR_SWAP_VW                      0U

/* CC6905S8-3FB050 and the board voltage divider. */
#define CURRENT_MONITOR_VREF_V              3.300f
#define CURRENT_MONITOR_ADC_FULL_SCALE       4096.0f
#define CURRENT_MONITOR_SENSOR_SENS_V_PER_A  0.0264f
#define CURRENT_MONITOR_BUS_DIVIDER_RATIO    301.0f
#define CURRENT_MONITOR_IU_SIGN              (-1.0f)
#define CURRENT_MONITOR_IV_SIGN              (-1.0f)
#define CURRENT_MONITOR_IW_SIGN              (-1.0f)

#endif
