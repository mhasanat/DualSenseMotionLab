#include "squat_leg.h"

#include <assert.h>
#include <math.h>
#include <string.h>

#define PI 3.14159265358979323846

typedef struct {
    SquatDetector detector;
    uint64_t step_ns, host, sensor;
    unsigned cal_ready, retries, gaps, holds, stage, emitted;
} Trial;

static void check_event(void *context, const char *label, uint64_t host)
{
    (void)host;
    Trial *trial = context;
    if (!strcmp(label, "calibration_ready"))
        ++trial->cal_ready;
    else if (!strcmp(label, "calibration_retry"))
        ++trial->retries;
    else if (!strcmp(label, "signal_gap"))
        ++trial->gaps;
    else if (!strcmp(label, "hold_stabilized"))
        ++trial->holds;
    else if (!strcmp(label, "phase_standing") || !strcmp(label, "phase_calibrating"))
        trial->stage = 0;
    else if (!strcmp(label, "phase_descending")) {
        assert(trial->stage == 0);
        trial->stage = 1;
    } else if (!strcmp(label, "phase_bottom")) {
        assert(trial->stage == 1 || (trial->stage == 3 && trial->detector.config.peak_hold));
        trial->stage = 2;
    } else if (!strcmp(label, "phase_ascending")) {
        assert(trial->stage == 2);
        trial->stage = 3;
    } else if (!strcmp(label, "squat_rep")) {
        assert(trial->stage == 3);
        ++trial->emitted;
    }
}

static void begin(Trial *trial, unsigned hz, bool peaks)
{
    SquatConfig config;
    squat_config_defaults(&config);
    if (peaks) {
        config.peak_assist = 1;
        config.peak_return_ratio = 0.26;
        config.min_drop = 0.06;
    }
    *trial = (Trial){.sensor = 60 * SQUAT_SECOND, .step_ns = SQUAT_SECOND / hz};
    squat_detector_init(&trial->detector, &config, 0, check_event, trial);
}

static void sample(Trial *trial, double vertical, double pitch, double pitch_rate)
{
    trial->host += trial->step_ns;
    trial->sensor += trial->step_ns;
    double perturbation = 0.02 * sin(90 * (double)trial->host / (double)SQUAT_SECOND);
    double force = 9.85 + vertical;
    SquatVector a = {{perturbation, force * cos(pitch) + perturbation, -force * sin(pitch)}};
    SquatVector g = {{pitch_rate + 0.024, -0.010 + perturbation * 0.08, 0.012}};
    uint64_t host = trial->host + (trial->host % 3) * 150000;
    if ((trial->host / trial->step_ns) % 2) {
        squat_sample(&trial->detector, SQUAT_GYRO, host, trial->sensor, g);
        squat_sample(&trial->detector, SQUAT_ACCEL, host, trial->sensor, a);
    } else {
        squat_sample(&trial->detector, SQUAT_ACCEL, host, trial->sensor, a);
        squat_sample(&trial->detector, SQUAT_GYRO, host, trial->sensor, g);
    }
}

static void still(Trial *trial, double duration, double pitch)
{
    uint64_t n = (uint64_t)(duration * (double)SQUAT_SECOND / (double)trial->step_ns);
    for (uint64_t i = 0; i < n; ++i)
        sample(trial, 0, pitch, 0);
}

static void movement(Trial *trial, double duration, double travel, double pitch, double pitch_change)
{
    uint64_t n = (uint64_t)(duration * (double)SQUAT_SECOND / (double)trial->step_ns);
    for (uint64_t i = 1; i <= n; ++i) {
        double u = (double)i / (double)n;
        double position = u * u * u * (10 + u * (-15 + 6 * u));
        double velocity = 30 * u * u * (1 - u) * (1 - u);
        double acceleration = 60 * u * (1 - u) * (1 - 2 * u);
        sample(trial, travel * acceleration / (duration * duration),
               pitch + pitch_change * position, pitch_change * velocity / duration);
    }
}

static void check_rep(Trial *trial, double descent, double ascent, double hold, double rest)
{
    unsigned before = trial->emitted;
    movement(trial, descent, -0.31, 0.32, 0.14);
    still(trial, hold, 0.46);
    assert(trial->emitted == before);
    if (hold > 0.7)
        assert(trial->detector.phase == BOTTOM);
    movement(trial, ascent, 0.31, 0.46, -0.14);
    still(trial, rest, 0.32);
    if (trial->emitted != before + 1) {
        fprintf(stderr, "Rep %.2f/%.2f hold %.2f: phase=%s speed=%.3f down=%.3f up=%.3f rejected=%llu\n",
                descent, ascent, hold, squat_phase_name(trial->detector.phase), trial->detector.speed,
                trial->detector.drop, trial->detector.rise, (unsigned long long)trial->detector.rejected);
    }
    assert(trial->emitted == before + 1);
    assert(trial->detector.repetitions == trial->emitted);
    assert(trial->detector.phase == STANDING);
}

static void rejects_and_recovers(void)
{
    Trial trial;
    begin(&trial, 460, false);
    for (unsigned i = 0; i < 1800; ++i) {
        double t = (double)i / 460;
        sample(&trial, 0.8 * sin(t * 4 * PI), 0.32, 0);
    }
    assert(trial.retries == 1 && !trial.cal_ready);
    still(&trial, 4.0, 0.32);
    assert(trial.cal_ready == 1);

    movement(&trial, 0.43, 0, 0.32, 0.90);
    movement(&trial, 0.52, 0, 1.22, -0.90);
    still(&trial, 1.0, 0.32);
    movement(&trial, 0.40, -0.04, 0.32, 0);
    movement(&trial, 0.40, 0.04, 0.32, 0);
    still(&trial, 1.0, 0.32);
    movement(&trial, 0.85, -0.30, 0.32, 0);
    still(&trial, 2.0, 0.32);
    assert(trial.detector.phase == BOTTOM && !trial.emitted);
    movement(&trial, 0.6, 0.11, 0.32, 0);
    still(&trial, 1.0, 0.32);
    assert(!trial.emitted);
    assert(trial.detector.phase == STANDING);

    movement(&trial, 0.9, -0.30, 0.32, 0);
    trial.host += SQUAT_SECOND;
    trial.sensor += SQUAT_SECOND;
    still(&trial, 4.0, 0.32);
    assert(trial.gaps == 1 && trial.cal_ready == 2 && !trial.emitted);
    check_rep(&trial, 0.90, 0.90, 0, 0.60);
}

static void duplicate_and_unpaired_reports(void)
{
    Trial trial;
    begin(&trial, 250, false);
    still(&trial, 4.0, 0);
    uint64_t frames = trial.detector.frames;
    uint64_t host = trial.detector.last_host;
    SquatVector accel = {{0, 9.85, 0}}, gyro = {{0.024, -0.010, 0.012}};
    squat_sample(&trial.detector, SQUAT_GYRO, trial.host, trial.sensor, gyro);
    squat_sample(&trial.detector, SQUAT_ACCEL, trial.host, trial.sensor, accel);
    assert(trial.detector.frames == frames);
    squat_sample(&trial.detector, SQUAT_GYRO, host + 10, trial.sensor + 10, gyro);
    squat_sample(&trial.detector, SQUAT_ACCEL, host + 20, trial.sensor + 20, accel);
    assert(trial.detector.frames == frames);
    squat_sample(&trial.detector, SQUAT_GYRO, host + 20, trial.sensor + 20, gyro);
    assert(trial.detector.frames == frames + 1);
}

static void validate_settings(void)
{
    SquatConfig config;
    squat_config_defaults(&config);
    FILE *file = tmpfile();
    assert(file && squat_config_write(&config, file));
    rewind(file);
    char error[128];
    SquatConfig restored = {0};
    assert(squat_config_read(&restored, file, error, sizeof error));
    assert(restored.start_speed == config.start_speed);
    fclose(file);
    file = tmpfile();
    assert(file);
    fputs("release_speed=0.18\n", file);
    rewind(file);
    assert(!squat_config_read(&config, file, error, sizeof error));
    fclose(file);
}

static void peak_cases(unsigned hz)
{
    Trial trial;
    begin(&trial, hz, true);
    still(&trial, 4.1, 0.32);
    movement(&trial, 0.45, 0, 0.32, 0.85);
    movement(&trial, 0.50, 0, 1.17, -0.85);
    still(&trial, 1.0, 0.32);
    assert(trial.emitted == 0);
    check_rep(&trial, 0.90, 0.85, 0, 0.58);
    check_rep(&trial, 0.34, 0.38, 0, 0.50);
    check_rep(&trial, 1.55, 1.55, 3.2, 0.80);
    for (unsigned rep = 0; rep < 3; ++rep) {
        movement(&trial, 0.38, -0.31, 0.32, 0.14);
        movement(&trial, 0.38, 0.31, 0.46, -0.14);
        still(&trial, 0.10, 0.32);
    }
    still(&trial, 1.0, 0.32);
    assert(trial.emitted == 6);
    movement(&trial, 0.85, -0.31, 0.32, 0);
    still(&trial, 1.2, 0.32);
    movement(&trial, 0.65, 0.06, 0.32, 0);
    still(&trial, 2.0, 0.32);
    assert(trial.emitted == 6);
}

static void peak_hold_with_shift(unsigned hz)
{
    Trial trial;
    begin(&trial, hz, true);
    trial.detector.config.peak_hold = 1;
    still(&trial, 4.1, 0.32);
    check_rep(&trial, 0.37, 0.39, 0, 0.5);

    movement(&trial, 0.90, -0.31, 0.32, 0.14);
    still(&trial, 0.18, 0.46);
    movement(&trial, 0.24, 0.021, 0.46, -0.04);
    still(&trial, 1.2, 0.42);
    assert(trial.emitted == 1 && trial.detector.phase == BOTTOM);
    assert(trial.holds == 1);
    movement(&trial, 0.84, 0.289, 0.42, -0.10);
    still(&trial, 1.0, 0.32);
    assert(trial.emitted == 2 && trial.detector.phase == STANDING);
}

static void peak_hold_interrupted(unsigned hz)
{
    Trial trial;
    begin(&trial, hz, true);
    trial.detector.config.peak_hold = 1;
    still(&trial, 4.1, 0.32);
    check_rep(&trial, 0.90, 0.85, 0, 0.58);

    movement(&trial, 0.90, -0.31, 0.32, 0.14);
    still(&trial, 1.2, 0.46);
    assert(trial.detector.phase == BOTTOM && trial.emitted == 1);

    trial.host += SQUAT_SECOND;
    trial.sensor += SQUAT_SECOND;
    sample(&trial, 0, 0.46, 0);
    assert(trial.gaps == 1 && trial.detector.phase == CALIBRATING);
    movement(&trial, 0.84, 0.31, 0.46, -0.14);
    still(&trial, 4.0, 0.32);
    assert(trial.cal_ready == 2 && trial.detector.phase == STANDING);
    assert(trial.emitted == 1 && trial.detector.repetitions == 1);

    check_rep(&trial, 0.34, 0.38, 0, 0.60);
}

static void leg_pose_requires_fresh_standing_and_travel(void)
{
    SquatDetector d = {.frames = 1, .last_host = SQUAT_SECOND};
    squat_config_defaults(&d.config);
    d.config.peak_assist = 1;
    SquatLegPose pose = {0};
    assert(!squat_leg_update(&pose, &d, true, d.last_host));

    d.phase = STANDING;
    assert(!squat_leg_update(&pose, &d, true, d.last_host));
    d.phase = DESCENDING;
    d.pulse.motion = (SquatIntegral){.seconds = 0.60, .position = -0.14};
    assert(!squat_leg_update(&pose, &d, true, d.last_host));
    d.phase = BOTTOM;
    d.pulse.motion.position = -0.04;
    assert(!squat_leg_update(&pose, &d, true, d.last_host));

    d.pulse.motion.position = -0.14;
    d.pulse.rotation_peak = 3.0;
    assert(!squat_leg_update(&pose, &d, true, d.last_host));
    d.pulse.rotation_peak = 0.6;
    assert(squat_leg_update(&pose, &d, true, d.last_host));
    d.phase = ASCENDING;
    assert(squat_leg_update(&pose, &d, true, d.last_host));
    d.phase = BOTTOM;
    assert(squat_leg_update(&pose, &d, true, d.last_host));
    assert(!squat_leg_update(&pose, &d, false, d.last_host));
    assert(!squat_leg_update(&pose, &d, true, d.last_host));

    d.phase = STANDING;
    assert(!squat_leg_update(&pose, &d, true, d.last_host));
    d.phase = BOTTOM;
    assert(squat_leg_update(&pose, &d, true, d.last_host));
    assert(!squat_leg_update(&pose, &d, true, d.last_host + SQUAT_SECOND));
    d.last_host += SQUAT_SECOND;
    assert(!squat_leg_update(&pose, &d, true, d.last_host));
}

int main(void)
{
    const unsigned rates[] = {100, 250, 460, 800};
    for (size_t i = 0; i < sizeof rates / sizeof *rates; ++i) {
        Trial trial;
        begin(&trial, rates[i], false);
        still(&trial, 4.1, 0.32);
        assert(trial.cal_ready == 1);
        check_rep(&trial, 0.90, 0.80, 0.00, 0.38);
        check_rep(&trial, 0.34, 0.37, 0.00, 0.36);
        check_rep(&trial, 0.34, 0.34, 0.00, 0.26);
        check_rep(&trial, 2.80, 2.90, 0.00, 0.60);
        check_rep(&trial, 1.05, 0.82, 3.50, 0.50);
        still(&trial, 3.0, 0.32);
        assert(trial.emitted == 5);
        peak_cases(rates[i]);
        peak_hold_with_shift(rates[i]);
        peak_hold_interrupted(rates[i]);
    }
    rejects_and_recovers();
    duplicate_and_unpaired_reports();
    validate_settings();
    leg_pose_requires_fresh_standing_and_travel();
    puts("Squat detector tests passed.");
}
