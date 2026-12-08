#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "device.h"
#include "recomp_keys.h"
#include "recording.h"
#include "squat_leg.h"

#include <errno.h>
#include <inttypes.h>
#include <locale.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#define GRAPH_POINTS 300

typedef struct {
    float accel, speed;
    bool valid;
} GraphPoint;

typedef struct {
    SquatConfig config;
    SquatDetector detector;
    SquatLegPose leg_pose;
    RecompKeys recomp_keys;
    SDL_Gamepad *pad;
    SDL_JoystickID requested;
    SDL_AudioStream *audio;
    float tone[5760];
    Recording recording;
    GraphPoint graph[GRAPH_POINTS];
    unsigned graph_next;
    Uint64 sensor_seen[2];
    Uint64 display_base, actual, missed, false_hits;
    bool active, actual_known, done, result_saved;
    bool recomp, recomp_focus, recomp_error;
    int exit_code;
    const char *config_path, *output;
    char device_status[160], status[160], diagnostic[80];
} App;

typedef enum { TOGGLE, RESET, EXIT, MORE, LESS, ZERO, MISSED, FALSE_HIT, REP_END } Action;

static const struct {
    Action action;
    SDL_FRect rect;
    const char *label;
} buttons[] = {
    {TOGGLE,    {36,  278, 236, 44}, NULL},
    {RESET,     {284, 278, 236, 44}, "Reset counter  [Triangle]"},
    {EXIT,      {532, 278, 172, 44}, "Exit  [Circle]"},
    {REP_END,   {716, 278, 208, 44}, "Mark rep end [T]"},
    {MORE,      {36,  350, 158, 32}, "Actual +1 [R1]"},
    {LESS,      {206, 350, 126, 32}, "Actual -1 [U]"},
    {ZERO,      {344, 350, 144, 32}, "Set actual 0"},
    {MISSED,    {500, 350, 190, 32}, "Report miss [D-Up]"},
    {FALSE_HIT, {702, 350, 222, 32}, "Report false [D-Down]"},
};

static volatile sig_atomic_t interrupted;

static void interrupt_counter(int signal_number)
{
    (void)signal_number;
    interrupted = 1;
}

static FILE *open_config(const char *path)
{
    wchar_t *wide = (wchar_t *)SDL_iconv_string("UTF-16LE", "UTF-8", path, strlen(path) + 1);
    FILE *file = wide ? _wfopen(wide, L"rb") : NULL;
    SDL_free(wide);
    return file;
}

static bool load_config(SquatConfig *config, const char *path)
{
    FILE *file = open_config(path);
    if (!file)
        return SDL_SetError("Cannot open settings file %s", path);
    squat_config_defaults(config);
    char error[128];
    bool ok = squat_config_read(config, file, error, sizeof error);
    fclose(file);
    return ok || SDL_SetError("%s: %s", path, error);
}

static void replay_event(void *context, const char *label, uint64_t host_ns)
{
    (void)context;
    printf("%" PRIu64 ",%s\n", host_ns, label);
}

static void replay_leg_update(SquatLegPose *pose, const SquatDetector *d, uint64_t now)
{
    bool previous = pose->crouched;
    if (squat_leg_update(pose, d, true, now) != previous)
        replay_event(NULL, pose->crouched ? "leg_crouch" : "leg_upright", now);
}

static void replay_leg_expire(SquatLegPose *pose, const SquatDetector *d, uint64_t now)
{
    uint64_t max_age = squat_leg_max_age_ns(d);
    if (pose->crouched && now > d->last_host && now - d->last_host > max_age)
        replay_leg_update(pose, d, d->last_host + max_age + 1);
}

static int replay_stream(const SquatConfig *config, bool trace_leg, uint64_t end_ns)
{
    SquatDetector detector;
    SquatLegPose pose = {0};
    uint64_t now = 0;
    printf("detector,%s\n", squat_version(config));
    squat_detector_init(&detector, config, 0, replay_event, NULL);
    char line[256], kind;
    while (fgets(line, sizeof line, stdin)) {
        uint64_t host, sensor;
        SquatVector value;
        int end = 0;
        if (sscanf(line, "%" SCNu64 ",%" SCNu64 ",%c,%lf,%lf,%lf%n",
                   &host, &sensor, &kind, &value.x[0], &value.x[1], &value.x[2], &end) != 6 ||
            line[end] != '\n' || (kind != 'a' && kind != 'g')) {
            fputs("Invalid squat replay event\n", stderr);
            return 2;
        }
        if (trace_leg) {
            now = SDL_max(now, host);
            replay_leg_expire(&pose, &detector, now);
        }
        squat_sample(&detector, kind == 'a' ? SQUAT_ACCEL : SQUAT_GYRO, host, sensor, value);
        if (trace_leg)
            replay_leg_update(&pose, &detector, now);
    }
    if (pose.crouched) {
        now = SDL_max(now, end_ns);
        replay_leg_expire(&pose, &detector, now);
        if (pose.crouched)
            replay_event(NULL, "leg_upright", now);
    }
    return ferror(stdin) || fflush(stdout) != 0;
}

static bool sensors_ready(const App *app, Uint64 now)
{
    const Uint64 max_age = SQUAT_SECOND / 2;
    return app->pad && app->sensor_seen[0] && app->sensor_seen[1] &&
        now - app->sensor_seen[0] < max_age && now - app->sensor_seen[1] < max_age;
}

static void io_error(App *app)
{
    app->exit_code = 1;
    SDL_snprintf(app->status, sizeof app->status, "Session write failed: %s", SDL_GetError());
    if (app->recording.events) {
        fclose(app->recording.events);
        app->recording.events = NULL;
    }
    app->active = false;
}

static void marker(App *app, const char *label, const char *source, Uint64 host, Uint64 read)
{
    if (app->active && !recording_marker(&app->recording, label, source, host, read))
        io_error(app);
}

static void update_recomp_key(App *app, bool down, Uint64 now)
{
    bool previous = app->recomp_keys.key_down;
    bool previous_error = app->recomp_error;
    app->recomp_error = !recomp_set_squat_key(&app->recomp_keys, down);
    if (app->recomp_keys.key_down != previous)
        marker(app, down ? "recomp_key_down" : "recomp_key_up", "recomp_bridge", now, now);
    else if (app->recomp_error && !previous_error)
        marker(app, down ? "recomp_key_down_blocked" : "recomp_key_up_blocked", "recomp_bridge", now, now);
}

static void update_recomp_bridge(App *app, Uint64 now)
{
    bool previous = app->recomp_focus;
    app->recomp_focus = app->active && recomp_in_foreground(&app->recomp_keys);
    if (app->recomp_focus != previous)
        marker(app, app->recomp_focus ? "recomp_focus_gained" : "recomp_focus_lost", "recomp_bridge", now, now);
    bool enabled = app->active && app->recomp_focus;
    update_recomp_key(app, squat_leg_update(&app->leg_pose, &app->detector, enabled, now), now);
}

static void detector_event(void *context, const char *label, uint64_t host_ns)
{
    App *app = context;
    marker(app, label, squat_version(&app->config), host_ns, SDL_GetTicksNS());
    if (!app->active)
        return;
    if (!strcmp(label, "squat_rep")) {
        if (app->audio && !SDL_PutAudioStreamData(app->audio, app->tone, (int)sizeof app->tone)) {
            SDL_DestroyAudioStream(app->audio);
            app->audio = NULL;
        }
    } else if (!strcmp(label, "calibration_retry")) {
        SDL_strlcpy(app->diagnostic, "Too much motion or too few samples. Retrying.", sizeof app->diagnostic);
    } else if (!strcmp(label, "signal_gap")) {
        SDL_strlcpy(app->diagnostic, "Signal gap. Stand still to recalibrate.", sizeof app->diagnostic);
    } else if (!strcmp(label, "calibration_ready")) {
        app->diagnostic[0] = '\0';
    } else if (!strncmp(label, "rejected_", 9)) {
        SDL_snprintf(app->diagnostic, sizeof app->diagnostic, "Last: %s", label + 9);
        for (char *c = app->diagnostic; *c; ++c)
            if (*c == '_')
                *c = ' ';
    }
}

static bool write_summary(App *app)
{
    FILE *file = recording_open_file(&app->recording, "summary.json");
    if (!file)
        return false;
    Uint64 total = app->detector.repetitions;
    fprintf(file, "{\n  \"detector_version\": \"%s\",\n  \"detected\": %" PRIu64 ",\n",
            squat_version(&app->config), total);
    if (app->actual_known) {
        fprintf(file, "  \"actual\": %" PRIu64 ",\n  \"detected_minus_actual\": %" PRId64 ",\n",
                app->actual, (Sint64)total - (Sint64)app->actual);
    } else {
        fputs("  \"actual\": null,\n  \"detected_minus_actual\": null,\n", file);
    }
    fprintf(file, "  \"reported_missed\": %" PRIu64 ",\n  \"reported_false\": %" PRIu64 ",\n"
                  "  \"rejected_candidates\": %" PRIu64 "\n}\n",
            app->missed, app->false_hits, app->detector.rejected);
    bool ok = !ferror(file);
    return (fclose(file) == 0 && ok) || SDL_SetError("Cannot write summary.json");
}

static void stop_session(App *app, const char *reason, Uint64 now)
{
    if (!app->active)
        return;
    if (app->recomp) {
        update_recomp_key(app, false, now);
        if (!app->active)
            return;
    }
    app->active = false;
    if (!write_summary(app) || !recording_finish(&app->recording, reason, now)) {
        io_error(app);
        return;
    }
    app->result_saved = true;
    const char *leaf = strrchr(app->recording.path, '\\');
    SDL_snprintf(app->status, sizeof app->status, "Saved (%s)  %s", reason,
                 leaf ? leaf + 1 : app->recording.path);
}

static void start_session(App *app, Uint64 now)
{
    if (!sensors_ready(app, now)) {
        SDL_strlcpy(app->status, "Waiting for live accelerometer and gyro data.", sizeof app->status);
        return;
    }
    // Settings edits take effect at the next session. Each take holds a full snapshot.
    if (!load_config(&app->config, app->config_path)) {
        SDL_strlcpy(app->status, SDL_GetError(), sizeof app->status);
        return;
    }
    if (app->recomp && !app->config.peak_assist) {
        SDL_strlcpy(app->status, "Use squat-peaks.ini for the Recomp bridge.", sizeof app->status);
        return;
    }
    const Trial trial = {
        .output = app->output, .protocol = squat_version(&app->config),
        .trial = app->recomp ? "live-recomp-squats" : "live-squat-counter",
        .grip = "natural-two-hand", .notes = "Standing reference captured at start of session"
    };
    app->result_saved = false;
    SDL_free(app->recording.path);
    if (!recording_begin(&app->recording, &trial, app->pad, false)) {
        io_error(app);
        return;
    }
    FILE *file = recording_open_file(&app->recording, "squat.ini");
    if (!file) {
        io_error(app);
        return;
    }
    bool written = squat_config_write(&app->config, file);
    if (fclose(file) != 0 || !written) {
        SDL_SetError("Cannot write settings snapshot");
        io_error(app);
        return;
    }
    app->actual = app->missed = app->false_hits = app->display_base = 0;
    app->actual_known = false;
    app->leg_pose = (SquatLegPose){0};
    app->recomp_focus = false;
    app->diagnostic[0] = '\0';
    SDL_zeroa(app->graph);
    app->graph_next = 0;
    app->active = true;
    app->exit_code = 0;
    SDL_strlcpy(app->status, "Recording raw sensors and detection events", sizeof app->status);
    squat_detector_init(&app->detector, &app->config, app->recording.start_ns, detector_event, app);
}

static void action(App *app, Action selected, const char *source, Uint64 timestamp, Uint64 now)
{
    if (selected == TOGGLE) {
        if (app->active)
            stop_session(app, "user_stop", now);
        else
            start_session(app, now);
        return;
    }
    if (selected == EXIT) {
        stop_session(app, "window_closed", now);
        app->done = true;
        return;
    }
    if (selected == RESET) {
        app->display_base = app->detector.repetitions;
        marker(app, "display_reset", source, now, now);
        return;
    }
    if (!app->active)
        return;
    switch (selected) {
        case MORE:
            app->actual_known = true;
            ++app->actual;
            marker(app, "actual_plus", source, now, now);
            break;
        case REP_END:
            app->actual_known = true;
            ++app->actual;
            if (timestamp < app->recording.start_ns || timestamp > now)
                timestamp = now;
            marker(app, "squat_rep_end", source, timestamp, now);
            break;
        case LESS:
            if (app->actual_known && app->actual) {
                --app->actual;
                marker(app, "actual_minus", source, now, now);
            }
            break;
        case ZERO:
            app->actual_known = true;
            app->actual = 0;
            marker(app, "actual_zero", source, now, now);
            break;
        case MISSED:
            ++app->missed;
            marker(app, "report_missed", source, now, now);
            break;
        case FALSE_HIT:
            ++app->false_hits;
            marker(app, "report_false", source, now, now);
            break;
        default:
            break;
    }
}

static void on_sensor(App *app, const SDL_GamepadSensorEvent *event, Uint64 read)
{
    if (event->sensor != SDL_SENSOR_ACCEL && event->sensor != SDL_SENSOR_GYRO)
        return;
    SquatSensor kind = event->sensor == SDL_SENSOR_ACCEL ? SQUAT_ACCEL : SQUAT_GYRO;
    app->sensor_seen[kind] = read;
    if (!app->active || event->timestamp < app->recording.start_ns)
        return;
    if (!recording_sample(&app->recording, event, read)) {
        io_error(app);
        return;
    }
    squat_sample(&app->detector, kind, event->timestamp, event->sensor_timestamp,
                 (SquatVector){{event->data[0], event->data[1], event->data[2]}});
}

static void handle_event(App *app, SDL_Window *window, SDL_Renderer *renderer, SDL_Event *event, Uint64 now)
{
    SDL_JoystickID id = app->pad ? SDL_GetGamepadID(app->pad) : 0;
    Uint64 timestamp = event->common.timestamp;
    switch (event->type) {
        case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
            if (id && event->gsensor.which == id)
                on_sensor(app, &event->gsensor, now);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (id && event->gdevice.which == id) {
                stop_session(app, "disconnected", now);
                SDL_CloseGamepad(app->pad);
                app->pad = NULL;
                SDL_zeroa(app->sensor_seen);
            }
            // Fall through to try any remaining DualSense.
            SDL_FALLTHROUGH;
        case SDL_EVENT_GAMEPAD_ADDED:
            if (!app->pad)
                app->pad = motion_device_open(app->requested, app->device_status, sizeof app->device_status);
            break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        case SDL_EVENT_QUIT:
            action(app, EXIT, "window", timestamp, now);
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            // The bridge consumes background sensor data while the game owns controller buttons.
            if (!id || event->gbutton.which != id || (app->recomp && SDL_GetKeyboardFocus() != window))
                break;
            switch (event->gbutton.button) {
                case SDL_GAMEPAD_BUTTON_SOUTH: action(app, TOGGLE, "controller", timestamp, now); break;
                case SDL_GAMEPAD_BUTTON_NORTH: action(app, RESET, "controller", timestamp, now); break;
                case SDL_GAMEPAD_BUTTON_EAST: action(app, EXIT, "controller", timestamp, now); break;
                case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: action(app, MORE, "controller", timestamp, now); break;
                case SDL_GAMEPAD_BUTTON_DPAD_UP: action(app, MISSED, "controller", timestamp, now); break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN: action(app, FALSE_HIT, "controller", timestamp, now); break;
                default: break;
            }
            break;
        case SDL_EVENT_KEY_DOWN:
            if (event->key.repeat)
                break;
            switch (event->key.key) {
                case SDLK_SPACE: action(app, TOGGLE, "keyboard", timestamp, now); break;
                case SDLK_R: action(app, RESET, "keyboard", timestamp, now); break;
                case SDLK_ESCAPE: action(app, EXIT, "keyboard", timestamp, now); break;
                case SDLK_A: action(app, MORE, "keyboard", timestamp, now); break;
                case SDLK_T: action(app, REP_END, "keyboard", timestamp, now); break;
                case SDLK_U: action(app, LESS, "keyboard", timestamp, now); break;
                case SDLK_0: action(app, ZERO, "keyboard", timestamp, now); break;
                case SDLK_M: action(app, MISSED, "keyboard", timestamp, now); break;
                case SDLK_F: action(app, FALSE_HIT, "keyboard", timestamp, now); break;
                default: break;
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (event->button.button == SDL_BUTTON_LEFT && SDL_ConvertEventToRenderCoordinates(renderer, event)) {
                SDL_FPoint point = {event->button.x, event->button.y};
                for (size_t i = 0; i < SDL_arraysize(buttons); ++i)
                    if (SDL_PointInRectFloat(&point, &buttons[i].rect)) {
                        action(app, buttons[i].action, "mouse", timestamp, now);
                        break;
                    }
            }
            break;
        default:
            break;
    }
}

static void color(SDL_Renderer *renderer, Uint8 r, Uint8 g, Uint8 b)
{
    SDL_SetRenderDrawColor(renderer, r, g, b, 255);
}

static void graph_render(SDL_Renderer *renderer, const App *app)
{
    const SDL_FRect area = {36, 442, 888, 112};
    color(renderer, 22, 34, 46);
    SDL_RenderFillRect(renderer, &area);
    color(renderer, 66, 84, 99);
    float middle = area.y + area.h / 2;
    SDL_RenderLine(renderer, area.x, middle, area.x + area.w, middle);
    for (int series = 0; series < 2; ++series) {
        if (series == 0)
            color(renderer, 117, 219, 192);
        else
            color(renderer, 252, 193, 114);
        float last_x = 0, last_y = 0;
        bool previous = false;
        for (unsigned i = 0; i < GRAPH_POINTS; ++i) {
            GraphPoint point = app->graph[(app->graph_next + i) % GRAPH_POINTS];
            float value = series == 0 ? point.accel / 4.0f : point.speed / 0.8f;
            float x = area.x + (float)i * area.w / (GRAPH_POINTS - 1);
            float y = middle - SDL_clamp(value, -1.0f, 1.0f) * (area.h / 2 - 1);
            if (previous && point.valid)
                SDL_RenderLine(renderer, last_x, last_y, x, y);
            last_x = x;
            last_y = y;
            previous = point.valid;
        }
    }
}

static void render(SDL_Renderer *renderer, App *app, Uint64 now)
{
    const SquatDetector *d = &app->detector;
    bool ready = sensors_ready(app, now);
    color(renderer, 13, 22, 32);
    SDL_RenderClear(renderer);
    color(renderer, 228, 237, 243);
    SDL_RenderDebugTextFormat(renderer, 36, 23, "SQUAT COUNTER%s",
                              app->config.peak_assist ? "  /  EXPERIMENTAL PEAK DETECTOR" : "");
    color(renderer, ready ? 117 : 242, ready ? 219 : 183, ready ? 192 : 115);
    if (ready)
        SDL_RenderDebugTextFormat(renderer, 36, 43, "DualSense connected (%s)  |  %s", connection_name(app->pad),
                                  app->audio ? "Audio ready" : "Audio unavailable");
    else
        SDL_RenderDebugText(renderer, 36, 43, app->device_status);
    color(renderer, 167, 185, 203);
    SDL_RenderDebugText(renderer, 36, 77, "DETECTED SQUATS");
    char count[32];
    SDL_snprintf(count, sizeof count, "%" PRIu64, d->repetitions - app->display_base);
    float scale = SDL_min(18.0f, 424.0f / (8.0f * (float)strlen(count)));
    SDL_SetRenderScale(renderer, scale, scale);
    color(renderer, 228, 237, 243);
    SDL_RenderDebugText(renderer, 36 / scale, 95 / scale, count);
    SDL_SetRenderScale(renderer, 1, 1);
    const char *phase = app->active ? squat_phase_name(d->phase) : app->result_saved ? "Session saved" : "Ready";
    if (app->active && !ready)
        phase = "Signal paused";
    if (!app->active && !app->result_saved && !ready)
        phase = "Waiting";
    SDL_SetRenderScale(renderer, 3, 3);
    color(renderer, 117, 219, 192);
    SDL_RenderDebugText(renderer, 156, 39, phase);
    SDL_SetRenderScale(renderer, 1, 1);
    if (app->active && d->phase == CALIBRATING) {
        SDL_RenderDebugTextFormat(renderer, 468, 155, "Stand still in your normal grip  |  %.0f",
                                  ceil(squat_countdown(d, now)));
    } else if (app->active) {
        SDL_RenderDebugTextFormat(renderer, 468, 155, "Vertical %+5.2f m/s2   Speed %+5.2f m/s", d->vertical, d->speed);
        if (app->config.peak_assist)
            SDL_RenderDebugTextFormat(renderer, 468, 173, "Positive peak %.2f m/s2   Window %.2f s",
                                      d->pulse.positive_max, d->pulse.motion.seconds);
        else
            SDL_RenderDebugTextFormat(renderer, 468, 173, "Travel down %.2f m    Up %.2f m", d->drop, d->rise);
    }
    if (app->recomp) {
        const char *output = app->recomp_error ? "Windows rejected the key event" :
            app->recomp_keys.key_down ? "squat held" : app->recomp_focus ? "upright" : "focus ringfit.exe to arm";
        SDL_RenderDebugTextFormat(renderer, 468, 198, "Recomp output  |  %s", output);
    }
    color(renderer, 170, 190, 210);
    const char *diagnostic = app->active ? app->diagnostic : app->status;
    SDL_RenderDebugTextFormat(renderer, 36, 251, "%.108s", diagnostic);
    for (size_t i = 0; i < SDL_arraysize(buttons); ++i) {
        Action selected = buttons[i].action;
        bool available = selected == TOGGLE ? (app->active || ready) : (selected <= EXIT || app->active);
        color(renderer, available ? 40 : 25, available ? 66 : 39, available ? 81 : 50);
        if (selected == TOGGLE && available)
            color(renderer, 38, 100, 89);
        SDL_RenderFillRect(renderer, &buttons[i].rect);
        color(renderer, available ? 234 : 135, available ? 242 : 154, available ? 245 : 170);
        const char *label = buttons[i].label;
        if (selected == TOGGLE)
            label = app->active ? "Stop & save  [X]" : "Start session  [X]";
        SDL_RenderDebugText(renderer, buttons[i].rect.x + 12, buttons[i].rect.y + (buttons[i].rect.h - 8) / 2, label);
    }
    color(renderer, 169, 187, 207);
    if (app->actual_known) {
        SDL_RenderDebugTextFormat(renderer, 36, 396,
            "Session total %" PRIu64 "   Actual %" PRIu64 "   Difference %+" PRId64
            "   Reported missed %" PRIu64 "   False %" PRIu64,
            d->repetitions, app->actual, (Sint64)d->repetitions - (Sint64)app->actual, app->missed, app->false_hits);
    } else {
        SDL_RenderDebugTextFormat(renderer, 36, 396, "Session total %" PRIu64
            "   Actual unconfirmed   Reported missed %" PRIu64 "   False %" PRIu64,
            d->repetitions, app->missed, app->false_hits);
    }
    graph_render(renderer, app);
    color(renderer, 117, 219, 192);
    SDL_RenderDebugText(renderer, 36, 567, "Vertical acceleration +/-4 m/s2");
    color(renderer, 252, 193, 114);
    SDL_RenderDebugText(renderer, 320, 567, "Vertical speed +/-0.8 m/s");
    color(renderer, 169, 187, 207);
    SDL_RenderDebugTextFormat(renderer, 36, 596, "Paired samples %" PRIu64 "   Rejected candidates %" PRIu64
        "   Calibration RMS %.2f m/s2, %.2f rad/s", d->frames, d->rejected, d->cal_accel_rms, d->cal_gyro_rms);
    SDL_RenderPresent(renderer);
}

static void open_audio(App *app)
{
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
        return;
    SDL_AudioSpec spec = {SDL_AUDIO_F32, 1, 48000};
    app->audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!app->audio)
        return;
    if (!SDL_ResumeAudioStreamDevice(app->audio)) {
        SDL_DestroyAudioStream(app->audio);
        app->audio = NULL;
        return;
    }
    for (size_t i = 0; i < SDL_arraysize(app->tone); ++i) {
        double t = (double)i / 48000;
        double envelope = fmin(1, fmin(t / 0.008, (0.12 - t) / 0.016));
        app->tone[i] = (float)(0.25 * envelope * sin(2 * SDL_PI_D * (t * 690 + t * t * 1100)));
    }
}

static int run_window(App *app)
{
    motion_device_hints();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD))
        return 1;
    SDL_Window *window;
    SDL_Renderer *renderer;
    if (!SDL_CreateWindowAndRenderer("DualSense Squat Counter", 960, 625, SDL_WINDOW_RESIZABLE, &window, &renderer))
        return 1;
    SDL_SetWindowMinimumSize(window, 760, 490);
    SDL_SetRenderLogicalPresentation(renderer, 960, 625, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    open_audio(app);
    app->pad = motion_device_open(app->requested, app->device_status, sizeof app->device_status);
    if (load_config(&app->config, app->config_path))
        SDL_strlcpy(app->status, "Start with X or click Start. Hold the controller naturally with both hands.",
                    sizeof app->status);
    else
        SDL_strlcpy(app->status, SDL_GetError(), sizeof app->status);
    Uint64 last_draw = 0;
    signal(SIGINT, interrupt_counter);
    while (!app->done) {
        SDL_Event event;
        if (SDL_WaitEventTimeout(&event, 10)) {
            for (unsigned i = 0;; ++i) {
                handle_event(app, window, renderer, &event, SDL_GetTicksNS());
                if (app->done || i == 2047 || !SDL_PollEvent(&event))
                    break;
            }
        }
        Uint64 now = SDL_GetTicksNS();
        if (interrupted) {
            stop_session(app, "interrupted", now);
            app->done = true;
        }
        if (app->active && !recording_flush(&app->recording, now))
            io_error(app);
        if (app->recomp)
            update_recomp_bridge(app, now);
        if (!app->done && now - last_draw >= SQUAT_SECOND / 50) {
            if (app->active) {
                app->graph[app->graph_next] = (GraphPoint){
                    (float)app->detector.vertical, (float)app->detector.speed,
                    app->detector.trajectory_ready && sensors_ready(app, now)
                };
                app->graph_next = (app->graph_next + 1) % GRAPH_POINTS;
            }
            render(renderer, app, now);
            last_draw = now;
        }
    }
    if (app->recomp && !recomp_set_squat_key(&app->recomp_keys, false)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Recomp bridge",
            "Windows blocked the Left Ctrl release. Tap Left Ctrl to clear the held key.", window);
        app->exit_code = 1;
    }
    if (app->audio)
        SDL_DestroyAudioStream(app->audio);
    if (app->pad)
        SDL_CloseGamepad(app->pad);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_free(app->recording.path);
    return app->exit_code;
}

int main(int argc, char **argv)
{
    setlocale(LC_NUMERIC, "C");
    App app = {.config_path = "squat.ini", .output = "recordings"};
    bool replay = false, trace_leg = false;
    uint64_t replay_end_ns = 0;
    for (int i = 1; i < argc; ++i) {
        const char *option = argv[i], *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(option, "--replay-stream")) {
            replay = true;
        } else if (!strcmp(option, "--replay-leg")) {
            replay = trace_leg = true;
        } else if (value && !strcmp(option, "--replay-end-ns")) {
            char *end;
            errno = 0;
            replay_end_ns = strtoull(value, &end, 10);
            if (value[0] < '0' || value[0] > '9' || *end || errno)
                return 2;
            ++i;
        } else if (!strcmp(option, "--recomp")) {
            app.recomp = true;
        } else if (value && !strcmp(option, "--config")) {
            app.config_path = argv[++i];
        } else if (value && !strcmp(option, "--output")) {
            app.output = argv[++i];
        } else if (value && !strcmp(option, "--device")) {
            char *end;
            errno = 0;
            unsigned long id = strtoul(value, &end, 10);
            if (value[0] < '0' || value[0] > '9' || *end || errno || !id || id > SDL_MAX_UINT32)
                return 2;
            app.requested = (SDL_JoystickID)id;
            ++i;
        } else {
            fputs("Usage: SquatCounter [--config FILE] [--output DIR] [--device ID] [--recomp]\n", stderr);
            return 2;
        }
    }
    if (replay) {
        if (!load_config(&app.config, app.config_path)) {
            fprintf(stderr, "%s\n", SDL_GetError());
            return 2;
        }
        if (trace_leg && !app.config.peak_assist) {
            fputs("Leg replay needs experimental peak settings such as squat-peaks.ini.\n", stderr);
            return 2;
        }
        return replay_stream(&app.config, trace_leg, replay_end_ns);
    }
    int result = run_window(&app);
    if (result && !app.exit_code)
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Squat Counter", SDL_GetError(), NULL);
    SDL_Quit();
    return result;
}
