#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "recording.h"

#include <errno.h>
#include <math.h>
#include <string.h>
#include <wchar.h>

#define NS_PER_SECOND 1000000000ULL

static wchar_t *wide_path(const char *path)
{
    return (wchar_t *)SDL_iconv_string("UTF-16LE", "UTF-8", path, SDL_strlen(path) + 1);
}

static FILE *open_file(const char *path)
{
    wchar_t *wide = wide_path(path);
    FILE *file = wide ? _wfopen(wide, L"wb") : NULL;
    SDL_free(wide);
    return file;
}

static char *file_path(const char *directory, const char *name)
{
    char *path = NULL;
    SDL_asprintf(&path, "%s\\%s", directory, name);
    return path;
}

FILE *recording_open_file(const Recording *recording, const char *name)
{
    char *path = file_path(recording->path, name);
    FILE *file = path ? open_file(path) : NULL;
    SDL_free(path);
    if (!file)
        SDL_SetError("Cannot open %s for writing", name);
    return file;
}

static void json_string(FILE *file, const char *value)
{
    if (!value) {
        fputs("null", file);
        return;
    }

    fputc('"', file);
    for (const unsigned char *c = (const unsigned char *)value; *c; ++c) {
        if (*c == '"' || *c == '\\') {
            fputc('\\', file);
            fputc(*c, file);
        } else if (*c < 32) {
            fprintf(file, "\\u%04x", (unsigned)*c);
        } else {
            fputc(*c, file);
        }
    }
    fputc('"', file);
}

const char *connection_name(SDL_Gamepad *pad)
{
    switch (SDL_GetGamepadConnectionState(pad)) {
        case SDL_JOYSTICK_CONNECTION_WIRED: return "wired";
        case SDL_JOYSTICK_CONNECTION_WIRELESS: return "wireless";
        default: return "unknown";
    }
}

static float reported_rate(SDL_Gamepad *pad, SDL_SensorType sensor)
{
    float rate = SDL_GetGamepadSensorDataRate(pad, sensor);
    return isfinite(rate) && rate > 0 ? rate : 0;
}

static bool write_manifest(const Recording *recording, const Trial *trial, SDL_Gamepad *pad,
                           bool simulated, const SDL_DateTime *utc)
{
    FILE *file = recording_open_file(recording, "manifest.json");
    if (!file)
        return SDL_SetError("Cannot open manifest.json for writing");

    int linked_version = SDL_GetVersion();
    fprintf(file, "{\n  \"schema_version\": 1,\n  \"recorder_version\": \"%s\",\n"
                  "  \"sdl_version\": \"%d.%d.%d\",\n", LAB_VERSION,
            SDL_VERSIONNUM_MAJOR(linked_version), SDL_VERSIONNUM_MINOR(linked_version),
            SDL_VERSIONNUM_MICRO(linked_version));
    fprintf(file, "  \"started_utc\": \"%04d-%02d-%02dT%02d:%02d:%02d.%09dZ\",\n",
            utc->year, utc->month, utc->day, utc->hour, utc->minute, utc->second, utc->nanosecond);
    fprintf(file, "  \"start_host_ns\": %llu,\n  \"requested_duration_ns\": %llu,\n"
                  "  \"source\": \"%s\",\n  \"participant\": ",
            (unsigned long long)recording->start_ns, (unsigned long long)trial->duration_ns,
            simulated ? "synthetic" : "sdl_gamepad");
    json_string(file, trial->participant);
    fputs(",\n  \"protocol\": ", file);
    json_string(file, trial->protocol);
    fputs(",\n  \"trial\": ", file);
    json_string(file, trial->trial);
    fputs(",\n  \"grip\": ", file);
    json_string(file, trial->grip);
    fputs(",\n  \"notes\": ", file);
    json_string(file, trial->notes);
    fputs(",\n  \"capture_mode\": ", file);
    const char *mode = "exercise";
    if (trial->mode == TRIAL_CALIBRATION)
        mode = "stationary_reference";
    if (trial->mode == TRIAL_GUIDED)
        mode = "guided_exercise";
    json_string(file, mode);
    fputs(",\n  \"reference_session\": ", file);
    json_string(file, trial->reference_session);
    fputs(",\n  \"device\": ", file);
    if (simulated) {
        fputs("null\n", file);
    } else {
        fputs("{\n    \"name\": ", file);
        json_string(file, SDL_GetGamepadName(pad));
        fprintf(file, ",\n    \"instance_id\": %u,\n    \"vendor_id\": %u,\n    \"product_id\": %u,\n"
                      "    \"product_version\": %u,\n    \"firmware_version\": %u,\n"
                      "    \"connection\": \"%s\",\n    \"reported_accel_hz\": %.9g,\n"
                      "    \"reported_gyro_hz\": %.9g\n  }\n",
                (unsigned)SDL_GetGamepadID(pad), (unsigned)SDL_GetGamepadVendor(pad),
                (unsigned)SDL_GetGamepadProduct(pad), (unsigned)SDL_GetGamepadProductVersion(pad),
                (unsigned)SDL_GetGamepadFirmwareVersion(pad), connection_name(pad),
                (double)reported_rate(pad, SDL_SENSOR_ACCEL), (double)reported_rate(pad, SDL_SENSOR_GYRO));
    }
    fputs("}\n", file);
    bool written = !ferror(file);
    if (fclose(file) != 0 || !written)
        return SDL_SetError("Cannot write manifest.json");
    return true;
}

bool recording_begin(Recording *recording, const Trial *trial, SDL_Gamepad *pad, bool simulated)
{
    SDL_Time wall_time;
    SDL_DateTime utc;
    *recording = (Recording){0};
    if (!SDL_GetCurrentTime(&wall_time) || !SDL_TimeToDateTime(wall_time, &utc, false) ||
        !SDL_CreateDirectory(trial->output))
        return false;

    char leaf[96];
    SDL_snprintf(leaf, sizeof leaf, "%04d%02d%02dT%02d%02d%02d.%09dZ-%lu",
                 utc.year, utc.month, utc.day, utc.hour, utc.minute, utc.second, utc.nanosecond,
                 (unsigned long)GetCurrentProcessId());
    recording->path = file_path(trial->output, leaf);
    if (!recording->path)
        return SDL_SetError("Cannot allocate recording path");
    wchar_t *wide = wide_path(recording->path);
    bool created = wide && CreateDirectoryW(wide, NULL);
    DWORD error = created ? 0 : GetLastError();
    SDL_free(wide);
    if (!created)
        return SDL_SetError("Cannot create a new session directory (Windows error %lu)", (unsigned long)error);

    recording->events = recording_open_file(recording, "events.csv");
    if (!recording->events)
        return SDL_SetError("Cannot open events.csv for writing");
    setvbuf(recording->events, NULL, _IOFBF, 65536);
    if (fputs("sequence,kind,host_time_ns,read_time_ns,sensor_time_ns,x,y,z,label,source\n",
              recording->events) == EOF || fflush(recording->events) != 0)
        return SDL_SetError("Cannot write events.csv header");

    recording->start_ns = SDL_GetTicksNS();
    recording->last_flush_ns = recording->start_ns;
    if (!SDL_GetCurrentTime(&wall_time) || !SDL_TimeToDateTime(wall_time, &utc, false))
        return false;
    return write_manifest(recording, trial, pad, simulated, &utc);
}

static Uint64 next_sequence(const Recording *recording)
{
    return recording->accel_count + recording->gyro_count + recording->marker_count;
}

bool recording_sample(Recording *recording, const SDL_GamepadSensorEvent *sample, Uint64 read_ns)
{
    bool accel = sample->sensor == SDL_SENSOR_ACCEL;
    int result = fprintf(recording->events, "%llu,%s,%llu,%llu,%llu,%.9g,%.9g,%.9g,,\n",
                         (unsigned long long)next_sequence(recording), accel ? "accel" : "gyro",
                         (unsigned long long)sample->timestamp, (unsigned long long)read_ns,
                         (unsigned long long)sample->sensor_timestamp, (double)sample->data[0],
                         (double)sample->data[1], (double)sample->data[2]);
    if (result < 0)
        return SDL_SetError("Cannot write sample to events.csv");
    if (accel)
        ++recording->accel_count;
    else
        ++recording->gyro_count;
    return true;
}

bool recording_marker(Recording *recording, const char *label, const char *source,
                      Uint64 event_ns, Uint64 read_ns)
{
    // Capture only passes fixed labels and source names with no CSV delimiters.
    if (fprintf(recording->events, "%llu,marker,%llu,%llu,,,,,%s,%s\n",
                (unsigned long long)next_sequence(recording), (unsigned long long)event_ns,
                (unsigned long long)read_ns, label, source) < 0)
        return SDL_SetError("Cannot write marker to events.csv");
    ++recording->marker_count;
    return true;
}

bool recording_flush(Recording *recording, Uint64 now)
{
    if (now - recording->last_flush_ns < NS_PER_SECOND)
        return true;
    if (fflush(recording->events) != 0)
        return SDL_SetError("Cannot flush events.csv (%s)", strerror(errno));
    recording->last_flush_ns = now;
    return true;
}

bool recording_finish(Recording *recording, const char *reason, Uint64 stop_ns)
{
    int result = fclose(recording->events);
    recording->events = NULL;
    if (result != 0)
        return SDL_SetError("Cannot close events.csv (%s)", strerror(errno));

    char *temporary = file_path(recording->path, "completion.json.tmp");
    char *final = file_path(recording->path, "completion.json");
    FILE *file = temporary ? open_file(temporary) : NULL;
    if (file) {
        bool written = fprintf(file,
                               "{\n  \"reason\": \"%s\",\n  \"stop_host_ns\": %llu,\n"
                               "  \"accel_count\": %llu,\n  \"gyro_count\": %llu,\n  \"marker_count\": %llu\n}\n",
                               reason, (unsigned long long)stop_ns,
                               (unsigned long long)recording->accel_count,
                               (unsigned long long)recording->gyro_count,
                               (unsigned long long)recording->marker_count) >= 0;
        bool closed = fclose(file) == 0;
        if (written && closed && final) {
            bool ok = SDL_RenamePath(temporary, final);
            SDL_free(temporary);
            SDL_free(final);
            return ok;
        }
    }
    SDL_free(temporary);
    SDL_free(final);
    return SDL_SetError("Cannot finalize completion.json");
}
