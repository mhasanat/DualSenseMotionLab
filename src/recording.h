#ifndef LAB_RECORDING_H
#define LAB_RECORDING_H

#include <SDL3/SDL.h>
#include <stdio.h>

#define LAB_VERSION "0.1.0"

typedef enum {
    TRIAL_EXERCISE,
    TRIAL_CALIBRATION,
    TRIAL_GUIDED
} TrialMode;

typedef struct {
    const char *output;
    const char *participant;
    const char *protocol;
    const char *trial;
    const char *grip;
    const char *notes;
    const char *reference_session;
    Uint64 duration_ns;
    TrialMode mode;
} Trial;

typedef struct {
    FILE *events;
    char *path;
    Uint64 start_ns;
    Uint64 last_flush_ns;
    Uint64 accel_count;
    Uint64 gyro_count;
    Uint64 marker_count;
} Recording;

bool recording_begin(Recording *recording, const Trial *trial, SDL_Gamepad *pad, bool simulated);
bool recording_sample(Recording *recording, const SDL_GamepadSensorEvent *sample, Uint64 read_ns);
bool recording_marker(Recording *recording, const char *label, const char *source,
                      Uint64 event_ns, Uint64 read_ns);
bool recording_flush(Recording *recording, Uint64 now);
bool recording_finish(Recording *recording, const char *reason, Uint64 stop_ns);
FILE *recording_open_file(const Recording *recording, const char *name);
const char *connection_name(SDL_Gamepad *pad);

#endif
