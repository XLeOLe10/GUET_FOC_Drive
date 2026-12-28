#ifndef DRIVE_DIAGNOSTICS_H
#define DRIVE_DIAGNOSTICS_H

/* Optional Watch mirrors and temporary timing/fault captures. Set uniformly
 * for all translation units. No control, protection or telemetry depends on
 * these probes. Bench captures also require AXIS_COMMAND_BENCH_ENABLE. */
#ifndef DRIVE_DIAGNOSTICS_ENABLE
#define DRIVE_DIAGNOSTICS_ENABLE 0
#endif
#if (DRIVE_DIAGNOSTICS_ENABLE != 0) && (DRIVE_DIAGNOSTICS_ENABLE != 1)
#error "DRIVE_DIAGNOSTICS_ENABLE must be 0 or 1"
#endif

#endif
