#ifndef APP_COMMON_XMATH_H
#define APP_COMMON_XMATH_H

#include <stdint.h>

/* Shared single-precision constants. */
#define XMATH_TWO_PI       6.28318530718f
#define XMATH_SQRT3_BY_2   0.86602540378f
#define Value_PI 3.14159265358979323846f

/* Scalar operations. */
float Value_fabsf(float x);
int Value_isinf(float x);
int Value_isnan(float x);
float Value_sqrtf(float x);

/* Limits and angle normalization. */
float Value_Limit(float val, float max, float min);
float Value_normalize(float angle);

/* Polynomial sine and cosine, input in radians. */
float fast_sin(float x);
float fast_cos(float x);
void fast_sin_cos(float x, float *sin_x, float *cos_x);

/* Space-vector modulation and coordinate transforms. */
void SVPWM(float alpha, float beta, float *du, float *dv, float *dw);
/* Legacy dq scale, for comparison only. */
void SVPWM_SectorReference(float d, float q, float sin_phi, float cos_phi, float *d_u, float *d_v, float *d_w);
void clarke(float *i_alpha, float *i_beta, float i_a, float i_b);
void park(float *i_d, float *i_q, float i_alpha, float i_beta, float sine, float cosine);
void ipark(float *u_alpha, float *u_beta, float u_d, float u_q, float sine, float cosine);

#endif
