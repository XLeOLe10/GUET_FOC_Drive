#ifndef FOC_CONFIG_H
#define FOC_CONFIG_H

/* Match TIM1 update frequency. PI periods are in seconds. */
#define FOC_CURRENT_FREQ_HZ       20000U
#define FOC_SPEED_FREQ_HZ         1000U
#define FOC_SPEED_DIVIDER         (FOC_CURRENT_FREQ_HZ / FOC_SPEED_FREQ_HZ)
#if !FOC_SPEED_FREQ_HZ || !FOC_CURRENT_FREQ_HZ
#error FOC loop frequencies must be positive
#elif (FOC_CURRENT_FREQ_HZ % FOC_SPEED_FREQ_HZ) || (FOC_SPEED_DIVIDER > 255U)
#error TIM1 requires an integer speed divider that fits uint8_t
#endif
#define FOC_CURRENT_TS            (1.0f / FOC_CURRENT_FREQ_HZ)
#define FOC_SPEED_TS              (1.0f / FOC_SPEED_FREQ_HZ)
#define FOC_SPEED_STEP_RPM        (200.0f / FOC_SPEED_FREQ_HZ)

#define FOC_ID_KP                 0.30f
#define FOC_ID_KI                 0.01f
#define FOC_IQ_KP                 0.35f
#define FOC_IQ_KI                 0.08f
#define FOC_SPEED_KP              0.15f
#define FOC_SPEED_KI              0.08f

#define FOC_ALIGN_U_DEFAULT       0.05f
#define FOC_ALIGN_U_MAX           0.05f
#define FOC_U_LIMIT               1.00f
#define FOC_PI_U_LIMIT            0.50f
#define FOC_PI_I_LIMIT            0.50f
#define FOC_TEST_CURRENT_LIMIT_A  0.30f
#define FOC_TEST_UQ_FF            0.00f
#define FOC_TEST_OPEN_LOOP_UQ     0.02f
#define FOC_TEST_SPEED_RPM        50.0f

#endif
