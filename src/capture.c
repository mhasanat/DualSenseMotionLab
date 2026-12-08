#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "device.h"
#include "guide.h"
#include "recording.h"

#include <errno.h>
#include <locale.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#define SECOND 1000000000ULL
#define SIM_PERIOD (SECOND / 100)

typedef struct {
    Trial trial;
    SDL_JoystickID device;
    bool list;
    bool headless;
    bool armed;
    bool simulated;
} Options;

typedef struct {
    const Options *options;
    SDL_Gamepad *pad;
    Recording recording;
    Guide guide;
    float accel[3];
    float gyro[3];
    Uint64 preview_accel;
    Uint64 preview_gyro;
    Uint64 simulated_next;
    bool recording_now;
    bool done;
    int exit_code;
    char status[160];
} Capture;

static volatile sig_atomic_t interrupted;

static void interrupt_capture(int signal_number)
{
    (void)signal_number;
    interrupted = 1;
}

static void usage(FILE *file)
{
    fputs("DualSense Motion Lab " LAB_VERSION "\n"
          "Usage: DualSenseMotionLab [--list | --headless] [options]\n"
          "  --list              List SDL gamepads and sensor capabilities, then exit\n"
          "  --device ID         Select a DualSense by its current SDL instance ID\n"
          "  --headless          Start immediately and exit after the requested duration\n"
          "  --armed             In headless mode, wait up to 120 seconds for the controller's Start button\n"
          "  --seconds N         Limit a take to N seconds (required with --headless)\n"
          "  --calibrate         Record a stationary, face-up reference (default: 10 seconds)\n"
          "  --guided            Show prompts for one squat, three squats and a controller tilt\n"
          "  --reference ID      Link an exercise take to a stationary session directory name\n"
          "  --output DIR        Session parent directory (default: ./recordings)\n"
          "  --participant ID    Participant alias\n"
          "  --protocol ID       Capture procedure and revision\n"
          "  --trial NAME        Intended activity or take name\n"
          "  --grip NAME         Controller placement or grip\n"
          "  --notes TEXT        Free-form notes\n"
          "  --simulate          Use generated test data instead of a controller\n"
          "  --help              Show this help\n", file);
}

static bool parse_options(int argc, char **argv, Options *options)
{
    options->trial.output = "recordings";
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!strcmp(arg, "--list")) {
            options->list = true;
        } else if (!strcmp(arg, "--headless")) {
            options->headless = true;
        } else if (!strcmp(arg, "--armed")) {
            options->armed = true;
        } else if (!strcmp(arg, "--simulate")) {
            options->simulated = true;
        } else if (!strcmp(arg, "--calibrate")) {
            if (options->trial.mode == TRIAL_GUIDED)
                return SDL_SetError("--calibrate and --guided are separate capture modes");
            options->trial.mode = TRIAL_CALIBRATION;
        } else if (!strcmp(arg, "--guided")) {
            if (options->trial.mode == TRIAL_CALIBRATION)
                return SDL_SetError("--guided and --calibrate are separate capture modes");
            options->trial.mode = TRIAL_GUIDED;
        } else {
            const char *value = ++i < argc ? argv[i] : NULL;
            if (!value || !*value || !strncmp(value, "--", 2))
                return SDL_SetError("Expected a value for %s", arg);
            if (!strcmp(arg, "--output")) {
                options->trial.output = value;
            } else if (!strcmp(arg, "--participant")) {
                options->trial.participant = value;
            } else if (!strcmp(arg, "--protocol")) {
                options->trial.protocol = value;
            } else if (!strcmp(arg, "--trial")) {
                options->trial.trial = value;
            } else if (!strcmp(arg, "--grip")) {
                options->trial.grip = value;
            } else if (!strcmp(arg, "--notes")) {
                options->trial.notes = value;
            } else if (!strcmp(arg, "--reference")) {
                if (strpbrk(value, "\\/:") || !strcmp(value, ".") || !strcmp(value, ".."))
                    return SDL_SetError("--reference expects the session directory name");
                options->trial.reference_session = value;
            } else if (!strcmp(arg, "--seconds")) {
                char *end;
                double seconds = strtod(value, &end);
                if (end == value || *end || !isfinite(seconds) || seconds < 0.01 || seconds > 86400)
                    return SDL_SetError("--seconds must be between 0.01 and 86400");
                options->trial.duration_ns = (Uint64)(seconds * (double)SECOND + 0.5);
            } else if (!strcmp(arg, "--device")) {
                char *end;
                errno = 0;
                unsigned long long id = strtoull(value, &end, 10);
                if (end == value || *end || value[0] < '0' || value[0] > '9' ||
                    errno || id == 0 || id > SDL_MAX_UINT32)
                    return SDL_SetError("--device must be a positive SDL instance ID");
                options->device = (SDL_JoystickID)id;
            } else {
                return SDL_SetError("Unknown option %s", arg);
            }
        }
    }
    if (options->trial.mode == TRIAL_CALIBRATION) {
        if (options->trial.reference_session || options->list)
            return SDL_SetError("--calibrate cannot be combined with --reference or --list");
        if (!options->trial.duration_ns)
            options->trial.duration_ns = 10 * SECOND;
        if (options->trial.duration_ns < 3 * SECOND)
            return SDL_SetError("A stationary reference needs at least 3 seconds");
    }
    if (options->trial.mode == TRIAL_GUIDED) {
        if (options->headless || options->list)
            return SDL_SetError("--guided requires the capture window");
        if (!options->trial.duration_ns)
            options->trial.duration_ns = 120 * SECOND;
        if (options->trial.duration_ns < 20 * SECOND)
            return SDL_SetError("A guided take needs at least 20 seconds");
        if (!options->trial.protocol)
            options->trial.protocol = "guided-squat-tilt-v1";
        if (!options->trial.trial)
            options->trial.trial = "one-squat-three-squats-and-tilt";
        if (!options->trial.grip)
            options->trial.grip = "natural-two-hand";
    }
    if (options->headless && !options->trial.duration_ns)
        return SDL_SetError("--headless requires --seconds");
    if (options->armed && (!options->headless || options->simulated))
        return SDL_SetError("--armed requires --headless and a real DualSense");
    if (options->list && (options->headless || options->simulated || options->device))
        return SDL_SetError("--list cannot be combined with --headless, --simulate or --device");
    if (options->simulated && options->device)
        return SDL_SetError("--simulate cannot be combined with --device");
    return true;
}

static int list_devices(void)
{
    int count;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    if (!ids) {
        fprintf(stderr, "Cannot enumerate gamepads: %s\n", SDL_GetError());
        return 1;
    }
    if (!count)
        puts("SDL reports no connected gamepads.");
    for (int i = 0; i < count; ++i) {
        SDL_Gamepad *pad = SDL_OpenGamepad(ids[i]);
        const char *name = SDL_GetGamepadNameForID(ids[i]);
        printf("%u | %s", (unsigned)ids[i], name ? name : "Unnamed gamepad");
        if (pad) {
            printf(" | %s | DualSense=%s | accel=%s | gyro=%s\n", connection_name(pad),
                   SDL_GetRealGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5 ? "yes" : "no",
                   SDL_GamepadHasSensor(pad, SDL_SENSOR_ACCEL) ? "yes" : "no",
                   SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO) ? "yes" : "no");
            SDL_CloseGamepad(pad);
        } else {
            printf(" | open failed: %s\n", SDL_GetError());
        }
    }
    SDL_free(ids);
    return 0;
}

static void select_device(Capture *capture)
{
    capture->pad = motion_device_open(capture->options->device, capture->status, sizeof capture->status);
    if (!capture->pad)
        return;
    capture->preview_accel = 0;
    capture->preview_gyro = 0;
    SDL_zeroa(capture->accel);
    SDL_zeroa(capture->gyro);
    SDL_strlcpy(capture->status, "Waiting for both sensor streams", sizeof capture->status);
}

static void capture_error(Capture *capture)
{
    SDL_snprintf(capture->status, sizeof capture->status, "Capture error: %s", SDL_GetError());
    fprintf(stderr, "%s\n", capture->status);
    if (capture->recording.events) {
        fclose(capture->recording.events);
        capture->recording.events = NULL;
    }
    if (capture->recording.path)
        fprintf(stderr, "Incomplete session: %s\n", capture->recording.path);
    capture->exit_code = 1;
    capture->recording_now = false;
    if (capture->options->headless)
        capture->done = true;
}

static void start_recording(Capture *capture)
{
    if (!capture->pad && !capture->options->simulated)
        return;
    SDL_free(capture->recording.path);
    if (!recording_begin(&capture->recording, &capture->options->trial, capture->pad,
                         capture->options->simulated)) {
        capture_error(capture);
        return;
    }
    capture->recording_now = true;
    capture->exit_code = 0;
    SDL_strlcpy(capture->status, "Recording", sizeof capture->status);
    printf("Recording: %s\n", capture->recording.path);
    fflush(stdout);
}

static void stop_recording(Capture *capture, const char *reason, Uint64 stop_ns)
{
    if (!capture->recording_now)
        return;

    capture->recording_now = false;
    if (!recording_finish(&capture->recording, reason, stop_ns)) {
        capture_error(capture);
        return;
    }
    const Recording *recording = &capture->recording;
    bool usable = recording->accel_count && recording->gyro_count &&
                  strcmp(reason, "disconnected") && strcmp(reason, "interrupted");
    capture->exit_code = usable ? 0 : 1;
    if (capture->options->headless)
        capture->done = true;
    SDL_snprintf(capture->status, sizeof capture->status, "Saved (%s): %llu accel, %llu gyro, %llu markers",
                 reason, (unsigned long long)recording->accel_count, (unsigned long long)recording->gyro_count,
                 (unsigned long long)recording->marker_count);
    printf("%s\n", capture->status);
    fflush(stdout);
}

static bool in_take(const Capture *capture, Uint64 event_ns)
{
    Uint64 start = capture->recording.start_ns;
    Uint64 duration = capture->options->trial.duration_ns;
    return capture->recording_now && event_ns >= start && (!duration || event_ns - start < duration);
}

static void ingest_sample(Capture *capture, const SDL_GamepadSensorEvent *sample, Uint64 read_ns)
{
    if (sample->sensor == SDL_SENSOR_ACCEL) {
        SDL_memcpy(capture->accel, sample->data, sizeof capture->accel);
        ++capture->preview_accel;
    } else if (sample->sensor == SDL_SENSOR_GYRO) {
        SDL_memcpy(capture->gyro, sample->data, sizeof capture->gyro);
        ++capture->preview_gyro;
    } else {
        return;
    }
    if (capture->pad && capture->preview_accel && capture->preview_gyro &&
        !strcmp(capture->status, "Waiting for both sensor streams"))
        SDL_strlcpy(capture->status, "Both sensors reporting", sizeof capture->status);
    if (in_take(capture, sample->timestamp) && !recording_sample(&capture->recording, sample, read_ns))
        capture_error(capture);
}

static void mark(Capture *capture, const char *label, const char *source,
                 Uint64 event_ns, Uint64 read_ns)
{
    if (in_take(capture, event_ns) &&
        !recording_marker(&capture->recording, label, source, event_ns, read_ns))
        capture_error(capture);
}

static void toggle_recording(Capture *capture, Uint64 read_ns)
{
    bool guided = capture->options->trial.mode == TRIAL_GUIDED;
    if (capture->recording_now) {
        stop_recording(capture, guided ? "interrupted" : "user_stop", read_ns);
        return;
    }
    start_recording(capture);
    if (guided && capture->recording_now) {
        Uint64 now = SDL_GetTicksNS();
        capture->guide = (Guide){.started_ns = now};
        mark(capture, guide_step(&capture->guide)->cue, "guide", now, now);
    }
}

static void advance_guide(Capture *capture, Uint64 now)
{
    if (!capture->recording_now)
        return;
    ++capture->guide.index;
    capture->guide.started_ns = now;
    const GuideStep *next = guide_step(&capture->guide);
    if (next)
        mark(capture, next->cue, "guide", now, now);
    else
        stop_recording(capture, "guide_complete", now);
}

static void confirm_guide(Capture *capture, const char *source, Uint64 event_ns, Uint64 read_ns)
{
    const GuideStep *step = guide_step(&capture->guide);
    if (in_take(capture, event_ns) && step && step->confirmation && event_ns >= capture->guide.started_ns) {
        mark(capture, step->confirmation, source, event_ns, read_ns);
        advance_guide(capture, read_ns);
    }
}

static void handle_event(Capture *capture, const SDL_Event *event, Uint64 read_ns)
{
    SDL_JoystickID id = capture->pad ? SDL_GetGamepadID(capture->pad) : 0;
    bool guided = capture->options->trial.mode == TRIAL_GUIDED;
    switch (event->type) {
        case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
            if (id && event->gsensor.which == id)
                ingest_sample(capture, &event->gsensor, read_ns);
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (id && event->type == SDL_EVENT_GAMEPAD_REMOVED && event->gdevice.which == id) {
                stop_recording(capture, "disconnected", read_ns);
                SDL_CloseGamepad(capture->pad);
                capture->pad = NULL;
            }
            if (!capture->options->simulated && !capture->pad && !capture->done)
                select_device(capture);
            break;
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            stop_recording(capture, guided ? "interrupted" : "window_closed", read_ns);
            capture->done = true;
            break;
        case SDL_EVENT_KEY_DOWN:
            if (event->key.repeat)
                break;
            if (event->key.key == SDLK_SPACE)
                toggle_recording(capture, read_ns);
            if (guided) {
                if (event->key.key == SDLK_RETURN)
                    confirm_guide(capture, "keyboard", event->key.timestamp, read_ns);
                if (event->key.key == SDLK_ESCAPE)
                    stop_recording(capture, "interrupted", read_ns);
                break;
            }
            if (event->key.key == SDLK_M)
                mark(capture, "sync", "keyboard", event->key.timestamp, read_ns);
            if (event->key.key >= SDLK_1 && event->key.key <= SDLK_9) {
                static const char *const labels[] = {
                    "stand", "squat", "squat_hold", "walk", "jog", "run", "hand_motion", "transition", "trial_end"
                };
                mark(capture, labels[event->key.key - SDLK_1], "keyboard", event->key.timestamp, read_ns);
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (guided && event->button.button == SDL_BUTTON_LEFT &&
                guide_action_at(event->button.x, event->button.y)) {
                if (capture->recording_now)
                    confirm_guide(capture, "mouse", event->button.timestamp, read_ns);
                else
                    toggle_recording(capture, read_ns);
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            if (!id || event->gbutton.which != id)
                break;
            if (event->gbutton.button == SDL_GAMEPAD_BUTTON_START &&
                (!capture->options->headless || capture->options->armed))
                toggle_recording(capture, read_ns);
            if (event->gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) {
                if (guided)
                    confirm_guide(capture, "controller", event->gbutton.timestamp, read_ns);
                else
                    mark(capture, "sync", "controller", event->gbutton.timestamp, read_ns);
            }
            break;
        default:
            break;
    }
}

static void simulate(Capture *capture, Uint64 now)
{
    while (capture->simulated_next <= now) {
        Uint64 tick = capture->simulated_next;
        float wave = (float)sin((double)tick / (double)SECOND * 8.0);
        SDL_GamepadSensorEvent sample = {
            .timestamp = tick, .sensor = SDL_SENSOR_ACCEL, .sensor_timestamp = tick,
            .data = {wave, SDL_STANDARD_GRAVITY, 0}
        };
        bool calibration = capture->options->trial.mode == TRIAL_CALIBRATION;
        if (calibration)
            sample.data[0] = wave * 0.02f;
        ingest_sample(capture, &sample, now);
        sample.sensor = SDL_SENSOR_GYRO;
        sample.data[0] = 0;
        sample.data[1] = calibration ? 0.004f + wave * 0.002f : wave * 0.1f;
        ingest_sample(capture, &sample, now);
        capture->simulated_next += SIM_PERIOD;
        if (capture->done)
            break;
    }
}

static void render(SDL_Renderer *renderer, const Capture *capture, Uint64 now)
{
    SDL_SetRenderDrawColor(renderer, 15, 22, 31, 255);
    SDL_RenderClear(renderer);
    SDL_SetRenderDrawColor(renderer, 220, 232, 244, 255);
    SDL_SetRenderScale(renderer, 2, 2);
    SDL_RenderDebugText(renderer, 16, 12, "DualSense Motion Lab");
    SDL_SetRenderScale(renderer, 1, 1);
    SDL_RenderDebugText(renderer, 32, 58, capture->status);
    if (capture->options->simulated) {
        SDL_RenderDebugText(renderer, 32, 80, "Source: synthetic test data");
    } else if (capture->pad) {
        SDL_RenderDebugTextFormat(renderer, 32, 80, "Device %u | %s | %s",
                                  (unsigned)SDL_GetGamepadID(capture->pad), SDL_GetGamepadName(capture->pad),
                                  connection_name(capture->pad));
    }
    if (capture->pad || capture->options->simulated) {
        SDL_SetRenderDrawColor(renderer, 129, 218, 203, 255);
        SDL_RenderDebugTextFormat(renderer, 32, 112, "Accel (m/s^2)   %9.3f %9.3f %9.3f   reports: %llu",
                                  (double)capture->accel[0], (double)capture->accel[1],
                                  (double)capture->accel[2], (unsigned long long)capture->preview_accel);
        SDL_RenderDebugTextFormat(renderer, 32, 134, "Gyro (rad/s)    %9.3f %9.3f %9.3f   reports: %llu",
                                  (double)capture->gyro[0], (double)capture->gyro[1],
                                  (double)capture->gyro[2], (unsigned long long)capture->preview_gyro);
    }
    if (capture->recording_now) {
        const Recording *take = &capture->recording;
        SDL_SetRenderDrawColor(renderer, 255, 165, 141, 255);
        SDL_RenderDebugTextFormat(renderer, 32, 166, "%6.1f s | captured %llu accel, %llu gyro, %llu marks",
                                  (double)(now - take->start_ns) / (double)SECOND,
                                  (unsigned long long)take->accel_count, (unsigned long long)take->gyro_count,
                                  (unsigned long long)take->marker_count);
    }
    SDL_SetRenderDrawColor(renderer, 185, 200, 215, 255);
    if (capture->options->trial.mode == TRIAL_CALIBRATION) {
        SDL_RenderDebugText(renderer, 32, 204, "Stationary reference: rest the controller face up on a flat surface.");
        SDL_RenderDebugText(renderer, 32, 226, "Press Space to start. Leave the controller still until the take ends.");
        SDL_RenderPresent(renderer);
        return;
    }
    SDL_RenderDebugText(renderer, 32, 204, "Space or controller Start  Start/stop   |   M or Cross  Sync mark");
    SDL_RenderDebugText(renderer, 32, 226, "1 Stand  2 Squat  3 Hold  4 Walk  5 Jog  6 Run");
    SDL_RenderDebugText(renderer, 32, 248, "7 Hand motion  8 Transition  9 Trial end");
    SDL_RenderPresent(renderer);
}

static int capture_loop(const Options *options)
{
    SDL_Window *window = NULL;
    SDL_Renderer *renderer = NULL;
    bool guided = options->trial.mode == TRIAL_GUIDED;
    if (!options->headless &&
        !SDL_CreateWindowAndRenderer("DualSense Motion Lab", 760, 282, 0, &window, &renderer)) {
        fprintf(stderr, "Cannot open capture window: %s\n", SDL_GetError());
        return 1;
    }

    Capture capture = {.options = options};
    if (options->simulated) {
        capture.simulated_next = SDL_GetTicksNS();
        SDL_strlcpy(capture.status, "Synthetic source ready", sizeof capture.status);
    } else {
        select_device(&capture);
    }
    if (options->headless) {
        if (!capture.pad && !options->simulated) {
            fprintf(stderr, "%s\n", capture.status);
            return 1;
        }
        if (options->armed) {
            puts("Armed: press Start on the DualSense to start recording.");
            fflush(stdout);
        } else {
            start_recording(&capture);
            if (options->simulated && capture.recording_now)
                capture.simulated_next = capture.recording.start_ns;
        }
    }

    Uint64 last_draw = 0;
    Uint64 arm_start = SDL_GetTicksNS();
    while (!capture.done) {
        SDL_Event event;
        if (SDL_WaitEventTimeout(&event, options->simulated ? 5 : 10)) {
            // Bound the drain so sustained traffic cannot starve deadline and shutdown checks.
            for (int i = 0;; ++i) {
                handle_event(&capture, &event, SDL_GetTicksNS());
                if (capture.done || i == 2047 || !SDL_PollEvent(&event))
                    break;
            }
        }
        Uint64 now = SDL_GetTicksNS();
        if (options->simulated && !capture.done)
            simulate(&capture, now);
        if (interrupted) {
            stop_recording(&capture, "interrupted", now);
            capture.done = true;
        }
        Uint64 duration = options->trial.duration_ns;
        if (capture.recording_now && duration && now - capture.recording.start_ns >= duration)
            stop_recording(&capture, guided ? "interrupted" : "duration", capture.recording.start_ns + duration);
        if (guided && capture.recording_now) {
            const GuideStep *step = guide_step(&capture.guide);
            if (step && step->duration_ns && now - capture.guide.started_ns >= step->duration_ns)
                advance_guide(&capture, now);
        }
        if (options->armed && !capture.recording_now && !capture.done && now - arm_start >= 120 * SECOND) {
            fprintf(stderr, "Timed out waiting for Start. No recording was started.\n");
            capture.exit_code = 1;
            capture.done = true;
        }
        if (capture.recording_now && !recording_flush(&capture.recording, now))
            capture_error(&capture);
        if (renderer && !capture.done &&
            (now - last_draw >= SECOND / 20 || capture.guide.started_ns > last_draw)) {
            if (guided)
                guide_render(renderer, &capture.guide, capture.recording_now, capture.pad || options->simulated,
                             capture.exit_code == 0, capture.status, capture.recording.path, now);
            else
                render(renderer, &capture, now);
            last_draw = now;
        }
    }
    if (capture.pad)
        SDL_CloseGamepad(capture.pad);
    if (renderer)
        SDL_DestroyRenderer(renderer);
    if (window)
        SDL_DestroyWindow(window);
    SDL_free(capture.recording.path);
    return capture.exit_code;
}

int main(int argc, char **argv)
{
    setlocale(LC_NUMERIC, "C");
    Options options = {0};
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        usage(stdout);
        return 0;
    }
    if (!parse_options(argc, argv, &options)) {
        fprintf(stderr, "%s\n", SDL_GetError());
        usage(stderr);
        return 2;
    }
    motion_device_hints();
    signal(SIGINT, interrupt_capture);
    SDL_InitFlags flags = options.list || options.headless ? 0 : SDL_INIT_VIDEO;
    if (!options.simulated)
        flags |= SDL_INIT_GAMEPAD;
    if (!SDL_Init(flags)) {
        fprintf(stderr, "SDL init failed: %s\n", SDL_GetError());
        return 1;
    }
    int result = options.list ? list_devices() : capture_loop(&options);
    SDL_Quit();
    return result;
}
