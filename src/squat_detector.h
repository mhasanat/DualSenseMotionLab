#ifndef LAB_SQUAT_DETECTOR_H
#define LAB_SQUAT_DETECTOR_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define SQUAT_VERSION "squat-v1"
#define SQUAT_PEAK_VERSION "squat-peak-v1"
#define SQUAT_PEAK_HOLD_VERSION "squat-peak-hold-v1"
#define SQUAT_SECOND UINT64_C(1000000000)

/* Name, default, minimum, maximum. Seconds, metres and SI units throughout. */
#define SQUAT_SETTINGS(X) \
    X(settle_s,           1.35, 0.10, 5.00) \
    X(calibration_s,      2.35, 1.00, 8.00) \
    X(cal_accel_rms,      0.28, 0.03, 1.00) \
    X(cal_gyro_rms,       0.17, 0.02, 0.50) \
    X(cal_gyro_mean,      0.14, 0.04, 0.35) \
    X(filter_s,           0.05, 0.01, 0.20) \
    X(orientation_s,      2.20, 0.25, 15.0) \
    X(velocity_leak_s,    8.00, 1.00, 40.0) \
    X(start_speed,        0.09, 0.02, 0.50) \
    X(release_speed,      0.04, 0.01, 0.20) \
    X(braking_accel,      0.10, 0.03, 1.00) \
    X(quiet_accel,        0.16, 0.04, 0.70) \
    X(quiet_gyro,         0.32, 0.08, 1.00) \
    X(quiet_s,            0.18, 0.06, 0.50) \
    X(min_drop,           0.10, 0.03, 0.50) \
    X(min_rise,           0.08, 0.02, 0.50) \
    X(min_return_ratio,   0.64, 0.30, 1.00) \
    X(min_leg_s,          0.16, 0.08, 0.50) \
    X(min_rep_s,          0.52, 0.25, 2.00) \
    X(max_leg_s,          7.00, 2.00, 15.0) \
    X(max_hold_s,       30.00, 1.00, 120.) \
    X(rearm_s,            0.13, 0.03, 0.80) \
    X(max_gap_s,          0.25, 0.05, 0.80) \
    X(peak_assist,        0.00, 0.00, 1.00) \
    X(peak_accel,         0.30, 0.12, 3.00) \
    X(peak_impulse,       0.11, 0.04, 0.60) \
    X(peak_brake_ratio,   0.48, 0.20, 0.95) \
    X(peak_return_ratio,  0.30, 0.20, 1.00) \
    X(peak_hold,          0.00, 0.00, 1.00) \
    X(hold_gyro_max,      1.60, 0.40, 6.00)

typedef struct {
#define SQUAT_FIELD(name, initial, min, max) double name;
    SQUAT_SETTINGS(SQUAT_FIELD)
#undef SQUAT_FIELD
} SquatConfig;

typedef struct { double x[3]; } SquatVector;
typedef enum { CALIBRATING, STANDING, DESCENDING, BOTTOM, ASCENDING } SquatPhase;
typedef enum { SQUAT_ACCEL, SQUAT_GYRO } SquatSensor;
typedef void (*SquatEvent)(void *context, const char *label, uint64_t host_ns);

typedef struct {
    uint64_t host_ns;
    uint64_t sensor_ns;
    SquatVector value;
    bool pending;
} SquatSample;

typedef struct {
    SquatVector mean;
    double squared_error;
} SquatStats;

typedef struct {
    double seconds, velocity, position;
} SquatIntegral;

typedef struct {
    uint64_t started, brake_peak_at, hold_at;
    double down, positive, brake;
    double positive_max, brake_peak;
    double lowest_position, held_drop, hold_quiet, rotation_peak;
    SquatIntegral motion, bottom, top;
} SquatPulse;

typedef struct {
    SquatConfig config;
    SquatEvent emit;
    void *context;
    SquatSample samples[2];
    SquatPhase phase;
    uint64_t last_host, last_sensor, phase_start, rep_start, rearm_until;
    uint64_t cal_start, cal_first, cal_count, repetitions, rejected, frames;
    SquatStats cal_accel, cal_gyro;
    SquatPulse pulse;
    SquatVector up, gyro_bias;
    double gravity, cal_accel_rms, cal_gyro_rms;
    double vertical, speed, drop, rise, quiet, peak_speed, rotation;
    bool braking, trajectory_ready;
} SquatDetector;

void squat_config_defaults(SquatConfig *config);
bool squat_config_read(SquatConfig *config, FILE *file, char *error, size_t size);
bool squat_config_write(const SquatConfig *config, FILE *file);
const char *squat_version(const SquatConfig *config);
void squat_detector_init(SquatDetector *detector, const SquatConfig *config, uint64_t host_ns,
                         SquatEvent emit, void *context);
void squat_sample(SquatDetector *detector, SquatSensor kind, uint64_t host_ns, uint64_t sensor_ns,
                  SquatVector value);
double squat_countdown(const SquatDetector *detector, uint64_t now);
const char *squat_phase_name(SquatPhase phase);

#endif
