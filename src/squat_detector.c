#include "squat_detector.h"

#include <ctype.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define GRAVITY 9.80665

static const struct {
    const char *name;
    size_t offset;
    double initial, min, max;
} settings[] = {
#define SQUAT_SETTING(name, initial, min, max) {#name, offsetof(SquatConfig, name), initial, min, max},
    SQUAT_SETTINGS(SQUAT_SETTING)
#undef SQUAT_SETTING
};

void squat_config_defaults(SquatConfig *config)
{
#define SQUAT_DEFAULT(name, initial, min, max) config->name = initial;
    SQUAT_SETTINGS(SQUAT_DEFAULT)
#undef SQUAT_DEFAULT
}

static char *trim(char *text)
{
    while (isspace((unsigned char)*text))
        ++text;
    char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1]))
        --end;
    *end = '\0';
    return text;
}

bool squat_config_read(SquatConfig *config, FILE *file, char *error, size_t size)
{
    char line[256];
    unsigned number = 0;
    bool seen[sizeof settings / sizeof *settings] = {0};
    while (fgets(line, sizeof line, file)) {
        ++number;
        if (!strchr(line, '\n') && !feof(file)) {
            snprintf(error, size, "Settings line %u is too long", number);
            return false;
        }
        char *start = line;
        if (number == 1 && !strncmp(start, "\xEF\xBB\xBF", 3))
            start += 3;
        char *comment = strpbrk(start, "#;");
        if (comment)
            *comment = '\0';
        char *key = trim(start);
        if (!*key)
            continue;
        char *value = strchr(key, '=');
        if (!value) {
            snprintf(error, size, "Expected name=value on settings line %u", number);
            return false;
        }
        *value++ = '\0';
        key = trim(key);
        value = trim(value);
        size_t i = 0;
        while (i < sizeof settings / sizeof *settings && strcmp(key, settings[i].name))
            ++i;
        if (i == sizeof settings / sizeof *settings || seen[i]) {
            snprintf(error, size, "Unknown or repeated setting on line %u: %.64s", number, key);
            return false;
        }
        char *end;
        double parsed = strtod(value, &end);
        if (value == end || *end || !isfinite(parsed) || parsed < settings[i].min || parsed > settings[i].max) {
            snprintf(error, size, "Settings line %u: %s needs a value from %.3g to %.3g",
                     number, key, settings[i].min, settings[i].max);
            return false;
        }
        *(double *)((char *)config + settings[i].offset) = parsed;
        seen[i] = true;
    }
    if (ferror(file)) {
        snprintf(error, size, "Cannot read squat settings");
        return false;
    }
    if (config->release_speed >= config->start_speed) {
        snprintf(error, size, "release_speed must be smaller than start_speed");
        return false;
    }
    if (config->peak_assist != 0 && config->peak_assist != 1) {
        snprintf(error, size, "peak_assist must be 0 or 1");
        return false;
    }
    if ((config->peak_hold != 0 && config->peak_hold != 1) || (config->peak_hold && !config->peak_assist)) {
        snprintf(error, size, "peak_hold requires peak_assist=1 and must be 0 or 1");
        return false;
    }
    if (config->peak_assist && config->peak_accel <= config->braking_accel) {
        snprintf(error, size, "peak_accel must be greater than braking_accel");
        return false;
    }
    return true;
}

const char *squat_version(const SquatConfig *config)
{
    if (config->peak_hold)
        return SQUAT_PEAK_HOLD_VERSION;
    return config->peak_assist ? SQUAT_PEAK_VERSION : SQUAT_VERSION;
}

bool squat_config_write(const SquatConfig *config, FILE *file)
{
    fprintf(file, "# %s settings snapshot\n", squat_version(config));
    for (size_t i = 0; i < sizeof settings / sizeof *settings; ++i) {
        double value = *(const double *)((const char *)config + settings[i].offset);
        fprintf(file, "%s=%.17g\n", settings[i].name, value);
    }
    return !ferror(file);
}

static double seconds(uint64_t ns)
{
    return (double)ns / (double)SQUAT_SECOND;
}

static SquatVector subtract(SquatVector a, SquatVector b)
{
    return (SquatVector){{a.x[0] - b.x[0], a.x[1] - b.x[1], a.x[2] - b.x[2]}};
}

static double dot(SquatVector a, SquatVector b)
{
    return a.x[0] * b.x[0] + a.x[1] * b.x[1] + a.x[2] * b.x[2];
}

static double magnitude(SquatVector a)
{
    return sqrt(dot(a, a));
}

static SquatVector scale(SquatVector a, double factor)
{
    return (SquatVector){{a.x[0] * factor, a.x[1] * factor, a.x[2] * factor}};
}

static SquatVector cross(SquatVector a, SquatVector b)
{
    return (SquatVector){{a.x[1] * b.x[2] - a.x[2] * b.x[1],
                          a.x[2] * b.x[0] - a.x[0] * b.x[2],
                          a.x[0] * b.x[1] - a.x[1] * b.x[0]}};
}

const char *squat_phase_name(SquatPhase phase)
{
    static const char *const names[] = {"Calibrating", "Standing", "Descending", "Bottom / holding", "Ascending"};
    return names[phase];
}

static void emit(SquatDetector *d, const char *label, uint64_t host)
{
    if (d->emit)
        d->emit(d->context, label, host);
}

static void change_phase(SquatDetector *d, SquatPhase phase, uint64_t host)
{
    static const char *const events[] = {
        "phase_calibrating", "phase_standing", "phase_descending", "phase_bottom", "phase_ascending"
    };
    d->phase = phase;
    d->phase_start = host;
    emit(d, events[phase], host);
}

static void start_calibration(SquatDetector *d, uint64_t host)
{
    d->cal_start = host;
    d->cal_first = 0;
    d->cal_count = 0;
    d->cal_accel = (SquatStats){0};
    d->cal_gyro = (SquatStats){0};
    d->pulse = (SquatPulse){0};
    d->vertical = d->speed = d->quiet = d->drop = d->rise = 0;
    d->trajectory_ready = false;
    change_phase(d, CALIBRATING, host);
}

void squat_detector_init(SquatDetector *d, const SquatConfig *config, uint64_t host, SquatEvent event, void *context)
{
    *d = (SquatDetector){.config = *config, .emit = event, .context = context};
    start_calibration(d, host);
}

double squat_countdown(const SquatDetector *d, uint64_t now)
{
    if (d->phase != CALIBRATING || now < d->cal_start)
        return 0;
    return fmax(0, d->config.settle_s + d->config.calibration_s - seconds(now - d->cal_start));
}

static void add_stats(SquatStats *stats, SquatVector value, uint64_t count)
{
    SquatVector delta = subtract(value, stats->mean);
    for (int i = 0; i < 3; ++i)
        stats->mean.x[i] += delta.x[i] / (double)count;
    stats->squared_error += dot(delta, subtract(value, stats->mean));
}

static void calibrate(SquatDetector *d, SquatVector accel, SquatVector gyro, uint64_t host)
{
    const SquatConfig *c = &d->config;
    if (seconds(host - d->cal_start) < c->settle_s)
        return;
    if (!d->cal_count) {
        d->cal_first = host;
        emit(d, "calibration_sampling", host);
    }
    ++d->cal_count;
    add_stats(&d->cal_accel, accel, d->cal_count);
    add_stats(&d->cal_gyro, gyro, d->cal_count);
    if (squat_countdown(d, host) > 0)
        return;
    d->gravity = magnitude(d->cal_accel.mean);
    d->cal_accel_rms = sqrt(fmax(0, d->cal_accel.squared_error) / (double)d->cal_count);
    d->cal_gyro_rms = sqrt(fmax(0, d->cal_gyro.squared_error) / (double)d->cal_count);
    if (d->cal_count < 20 || seconds(host - d->cal_first) < 0.80 * c->calibration_s ||
        fabs(d->gravity - GRAVITY) > 0.35 || magnitude(d->cal_gyro.mean) > c->cal_gyro_mean ||
        d->cal_accel_rms > c->cal_accel_rms || d->cal_gyro_rms > c->cal_gyro_rms) {
        emit(d, "calibration_retry", host);
        start_calibration(d, host);
        return;
    }
    d->gyro_bias = d->cal_gyro.mean;
    d->up = scale(d->cal_accel.mean, 1.0 / d->gravity);
    d->trajectory_ready = true;
    d->rearm_until = host;
    emit(d, "calibration_ready", host);
    change_phase(d, STANDING, host);
}

static void end_candidate(SquatDetector *d, uint64_t host, const char *result)
{
    if (strcmp(result, "squat_rep") == 0)
        ++d->repetitions;
    else
        ++d->rejected;
    emit(d, result, host);
    d->speed = d->drop = d->rise = 0;
    d->pulse = (SquatPulse){0};
    d->rearm_until = host + (uint64_t)(d->config.rearm_s * (double)SQUAT_SECOND);
    change_phase(d, STANDING, host);
}

static bool stopped(const SquatDetector *d, bool descending)
{
    double speed = descending ? -d->speed : d->speed;
    return d->braking && (speed <= d->config.release_speed ||
        (d->quiet >= d->config.quiet_s && speed < 0.55 * d->peak_speed));
}

static double rest_position(const SquatIntegral *motion)
{
    return motion->position - 0.5 * motion->velocity * motion->seconds;
}

static bool stabilize_hold(SquatDetector *d, uint64_t host, double dt)
{
    const SquatConfig *c = &d->config;
    SquatPulse *pulse = &d->pulse;
    if (!c->peak_hold || (d->phase != BOTTOM && d->phase != ASCENDING))
        return false;
    if (!pulse->hold_at && pulse->rotation_peak > c->hold_gyro_max)
        return false;

    // Let a brief shake interrupt the steady signal without erasing the whole dwell.
    bool steady = fabs(d->speed) < 0.12 && fabs(d->vertical) < 2 * c->quiet_accel &&
        d->rotation < c->quiet_gyro;
    pulse->hold_quiet = fmax(0, pulse->hold_quiet + (steady ? dt : -2 * dt));
    if (pulse->hold_quiet < 0.42)
        return false;

    double distance = rest_position(&pulse->motion);
    double drop = pulse->held_drop - distance;
    if (drop < fmax(c->min_drop, 0.5 * pulse->held_drop))
        return false;

    uint64_t hold_at = pulse->hold_at;
    *pulse = (SquatPulse){
        .started = pulse->started, .hold_at = hold_at ? hold_at : host, .held_drop = drop,
    };
    d->speed = 0;
    if (!hold_at)
        emit(d, "hold_stabilized", host);
    if (d->phase != BOTTOM)
        change_phase(d, BOTTOM, host);
    return true;
}

static void finish_peak_candidate(SquatDetector *d, double down, uint64_t host)
{
    const SquatConfig *c = &d->config;
    const SquatPulse *pulse = &d->pulse;
    double duration = pulse->motion.seconds;
    double bottom_time = pulse->bottom.seconds;
    // The top boundaries constrain velocity to zero. Subtract the constant
    // acceleration offset that accounts for the measured terminal velocity.
    double offset = pulse->motion.velocity / duration;
    double bottom = pulse->bottom.position - 0.5 * offset * bottom_time * bottom_time;
    double top = pulse->motion.position - 0.5 * offset * duration * duration;
    d->drop = pulse->hold_at ? pulse->held_drop : -bottom;
    d->rise = pulse->hold_at ? top : top - bottom;
    bool too_short = (!pulse->hold_at && bottom_time < c->min_leg_s) || d->drop < c->min_drop;
    bool returned = d->rise >= fmax(c->min_rise, c->peak_return_ratio * d->drop);
    const char *result = too_short ? "rejected_short_descent" :
                         returned ? "squat_rep" : "rejected_short_return";

    // Rebase the samples already seen after the top for the next descent.
    double tail = duration - pulse->top.seconds;
    SquatIntegral next = {
        .seconds = tail,
        .velocity = pulse->motion.velocity - pulse->top.velocity,
        .position = pulse->motion.position - pulse->top.position - pulse->top.velocity * tail
    };
    uint64_t peak_at = pulse->brake_peak_at;
    end_candidate(d, host, result);
    if (down > 0 && next.velocity < 0)
        d->pulse = (SquatPulse){.started = peak_at, .down = -next.velocity, .motion = next};
}

static void track_peaks(SquatDetector *d, uint64_t host, double dt)
{
    const SquatConfig *c = &d->config;
    SquatPulse *pulse = &d->pulse;
    double up = fmax(0, d->vertical - c->braking_accel);
    double down = fmax(0, -d->vertical - c->braking_accel);
    double in_phase = seconds(host - d->phase_start);

    if (!pulse->started && down > 0)
        pulse->started = host;
    if (pulse->started) {
        pulse->motion.position += (pulse->motion.velocity + 0.5 * d->vertical * dt) * dt;
        pulse->motion.velocity += d->vertical * dt;
        pulse->motion.seconds += dt;
        pulse->lowest_position = fmin(pulse->lowest_position, pulse->motion.position);
        pulse->rotation_peak = fmax(pulse->rotation_peak, d->rotation);
    }
    d->speed = pulse->motion.velocity;
    if (d->phase >= DESCENDING && !pulse->brake_peak_at && d->vertical > pulse->positive_max) {
        pulse->positive_max = d->vertical;
        pulse->bottom = pulse->motion;
    }

    if (d->phase == BOTTOM && pulse->hold_at && seconds(host - pulse->hold_at) > c->max_hold_s) {
        end_candidate(d, host, "rejected_hold_timeout");
        return;
    }
    if (stabilize_hold(d, host, dt))
        return;

    switch (d->phase) {
        case STANDING:
            pulse->down = fmax(0, pulse->down + (down - up) * dt);
            if (pulse->down == 0 || d->quiet >= c->quiet_s)
                *pulse = (SquatPulse){0};
            if (pulse->down >= c->peak_impulse)
                change_phase(d, DESCENDING, host);
            break;
        case DESCENDING:
            pulse->positive = fmax(0, pulse->positive + (up - down) * dt);
            if (in_phase > c->max_leg_s || (d->quiet >= c->quiet_s && pulse->positive < c->peak_impulse / 2))
                end_candidate(d, host, "rejected_descent_timeout");
            else if (pulse->positive >= c->peak_impulse / 2 && pulse->positive_max >= c->peak_accel)
                change_phase(d, BOTTOM, host);
            break;
        case BOTTOM:
            pulse->positive += up * dt;
            if (in_phase > c->max_hold_s)
                end_candidate(d, host, "rejected_hold_timeout");
            else if ((!pulse->hold_at || pulse->motion.position - pulse->lowest_position >= 0.035) &&
                     (d->speed >= c->peak_impulse || (down > 0 && pulse->positive >= c->peak_impulse)))
                change_phase(d, ASCENDING, host);
            break;
        case ASCENDING: {
            pulse->positive += up * dt;
            pulse->brake += down * dt;
            if (down > pulse->brake_peak) {
                pulse->brake_peak = down;
                pulse->brake_peak_at = host;
                pulse->top = pulse->motion;
            }
            bool peak_passed = pulse->brake_peak - down >= fmax(c->braking_accel, 0.30 * pulse->brake_peak);
            double ascent_time = pulse->top.seconds - (pulse->hold_at ? 0 : pulse->bottom.seconds);
            if (in_phase > c->max_leg_s)
                end_candidate(d, host, "rejected_ascent_timeout");
            else if (peak_passed && pulse->brake >= fmax(c->peak_impulse, 0.5 * c->peak_brake_ratio * pulse->positive) &&
                     (pulse->hold_at || pulse->top.seconds >= c->min_rep_s) && ascent_time >= c->min_leg_s)
                finish_peak_candidate(d, down, host);
            break;
        }
        case CALIBRATING:
            break;
    }
}

static void track(SquatDetector *d, SquatVector accel, SquatVector gyro, uint64_t host, double dt)
{
    const SquatConfig *c = &d->config;
    gyro = subtract(gyro, d->gyro_bias);
    d->rotation = magnitude(gyro);
    // World-up expressed in controller coordinates rotates opposite to the controller.
    SquatVector prediction = subtract(d->up, scale(cross(gyro, d->up), dt));
    double accel_mag = magnitude(accel);
    bool near_gravity = fabs(accel_mag - d->gravity) < 0.30;
    if (near_gravity && d->phase == STANDING && fabs(d->speed) < c->release_speed &&
        d->rotation < c->quiet_gyro) {
        SquatVector accel_up = scale(accel, 1 / accel_mag);
        prediction = subtract(prediction, scale(subtract(prediction, accel_up), dt / (c->orientation_s + dt)));
    }
    d->up = scale(prediction, 1 / magnitude(prediction));
    double projected = dot(accel, d->up) - d->gravity;
    d->vertical += (projected - d->vertical) * dt / (c->filter_s + dt);
    bool quiet = fabs(d->vertical) < c->quiet_accel && d->rotation < c->quiet_gyro && near_gravity;
    d->quiet = quiet ? d->quiet + dt : 0;

    if (c->peak_assist) {
        if (d->phase == STANDING && d->quiet >= c->quiet_s && near_gravity)
            d->gravity += projected * dt / (8 + dt);
        track_peaks(d, host, dt);
        return;
    }

    if (d->phase == STANDING && host < d->rearm_until) {
        d->speed = 0;
        return;
    }
    d->speed += (d->vertical - d->speed / c->velocity_leak_s) * dt;
    double in_phase = seconds(host - d->phase_start);
    switch (d->phase) {
        case STANDING:
            if (d->vertical < -c->braking_accel)
                d->quiet = 0;
            if (d->quiet >= c->quiet_s && fabs(d->speed) < c->start_speed) {
                d->speed = 0;
                d->drop = 0;
                if (near_gravity)
                    d->gravity += projected * dt / (8 + dt);
            }
            d->drop = fmax(0, d->drop - d->speed * dt);
            if (d->speed <= -c->start_speed) {
                d->rep_start = host;
                d->peak_speed = -d->speed;
                d->braking = false;
                change_phase(d, DESCENDING, host);
            }
            break;
        case DESCENDING:
            d->drop += fmax(0, -d->speed) * dt;
            d->peak_speed = fmax(d->peak_speed, -d->speed);
            d->braking |= d->vertical >= c->braking_accel;
            if (in_phase > c->max_leg_s)
                end_candidate(d, host, "rejected_descent_timeout");
            else if (stopped(d, true)) {
                if (d->drop < c->min_drop || in_phase < c->min_leg_s)
                    end_candidate(d, host, "rejected_short_descent");
                else {
                    if (d->quiet >= c->quiet_s && fabs(d->speed) < c->start_speed)
                        d->speed = 0;
                    d->rise = 0;
                    change_phase(d, BOTTOM, host);
                }
            }
            break;
        case BOTTOM:
            if (d->quiet >= c->quiet_s && fabs(d->speed) < c->start_speed) {
                d->speed = 0;
                d->rise = 0;
            }
            d->rise = fmax(0, d->rise + d->speed * dt);
            if (in_phase > c->max_hold_s)
                end_candidate(d, host, "rejected_hold_timeout");
            else if (d->speed >= c->start_speed) {
                d->peak_speed = d->speed;
                d->braking = false;
                change_phase(d, ASCENDING, host);
            }
            break;
        case ASCENDING:
            d->rise += fmax(0, d->speed) * dt;
            d->peak_speed = fmax(d->peak_speed, d->speed);
            d->braking |= d->vertical <= -c->braking_accel;
            if (in_phase > c->max_leg_s)
                end_candidate(d, host, "rejected_ascent_timeout");
            else if (stopped(d, false)) {
                bool complete = d->rise >= fmax(c->min_rise, c->min_return_ratio * d->drop) &&
                    in_phase >= c->min_leg_s && seconds(host - d->rep_start) >= c->min_rep_s;
                end_candidate(d, host, complete ? "squat_rep" : "rejected_short_return");
            }
            break;
        case CALIBRATING:
            break;
    }
}

static void frame(SquatDetector *d, SquatVector accel, SquatVector gyro, uint64_t host, uint64_t sensor)
{
    double dt = 0;
    bool discontinuity = false;
    if (d->frames) {
        uint64_t previous = d->last_host;
        uint64_t current = host;
        if (sensor && d->last_sensor) {
            previous = d->last_sensor;
            current = sensor;
        }
        if (current == previous && (host <= d->last_host ||
            seconds(host - d->last_host) <= d->config.max_gap_s))
            return;  // Duplicate report.
        if (current > previous)
            dt = seconds(current - previous);
        discontinuity = current <= previous || host < d->last_host ||
            dt > d->config.max_gap_s || seconds(host - d->last_host) > d->config.max_gap_s;
    }
    ++d->frames;
    d->last_host = host;
    d->last_sensor = sensor;
    if (discontinuity) {
        emit(d, "signal_gap", host);
        start_calibration(d, host);
    }
    if (d->phase == CALIBRATING)
        calibrate(d, accel, gyro, host);
    else
        track(d, accel, gyro, host, dt);
}

void squat_sample(SquatDetector *d, SquatSensor kind, uint64_t host, uint64_t sensor, SquatVector value)
{
    for (int i = 0; i < 3; ++i)
        if (!isfinite(value.x[i]) || fabs(value.x[i]) > 1000) {
            d->samples[0].pending = d->samples[1].pending = false;
            return;
        }
    d->samples[kind] = (SquatSample){host, sensor, value, true};
    SquatSample *a = &d->samples[SQUAT_ACCEL], *g = &d->samples[SQUAT_GYRO];
    if (!a->pending || !g->pending)
        return;
    bool sensor_clock = a->sensor_ns && g->sensor_ns;
    uint64_t a_clock = sensor_clock ? a->sensor_ns : a->host_ns;
    uint64_t g_clock = sensor_clock ? g->sensor_ns : g->host_ns;
    if (a_clock == g_clock) {
        a->pending = g->pending = false;
        frame(d, a->value, g->value, a->host_ns > g->host_ns ? a->host_ns : g->host_ns,
              sensor_clock ? a_clock : 0);
    } else {
        (a_clock < g_clock ? a : g)->pending = false;
    }
}
