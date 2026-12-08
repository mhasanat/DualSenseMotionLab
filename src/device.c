#include "device.h"

void motion_device_hints(void)
{
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "auto");
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
}

SDL_Gamepad *motion_device_open(SDL_JoystickID requested, char *status, size_t status_size)
{
    int count;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    if (!ids) {
        SDL_snprintf(status, status_size, "Enumeration failed: %s", SDL_GetError());
        return NULL;
    }

    SDL_JoystickID selected = 0;
    for (int i = 0; i < count; ++i) {
        if (SDL_GetRealGamepadTypeForID(ids[i]) != SDL_GAMEPAD_TYPE_PS5 ||
            (requested && requested != ids[i]))
            continue;
        if (selected) {
            SDL_strlcpy(status, "Multiple DualSense devices. Use --list and --device ID.", status_size);
            SDL_free(ids);
            return NULL;
        }
        selected = ids[i];
    }
    SDL_free(ids);
    if (!selected) {
        SDL_strlcpy(status, requested ? "Waiting for selected SDL instance ID"
                                     : "Connect a DualSense via USB or Bluetooth", status_size);
        return NULL;
    }

    SDL_Gamepad *pad = SDL_OpenGamepad(selected);
    if (!pad) {
        SDL_snprintf(status, status_size, "Cannot open controller: %s", SDL_GetError());
        return NULL;
    }
    if (!SDL_GamepadHasSensor(pad, SDL_SENSOR_ACCEL) || !SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO)) {
        SDL_strlcpy(status, "SDL needs both sensors. Check the connection or input remapper.", status_size);
        SDL_CloseGamepad(pad);
        return NULL;
    }
    if (!SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_ACCEL, true) ||
        !SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_GYRO, true)) {
        SDL_snprintf(status, status_size, "Cannot enable sensors: %s", SDL_GetError());
        SDL_CloseGamepad(pad);
        return NULL;
    }
    SDL_strlcpy(status, "Waiting for both sensor streams", status_size);
    return pad;
}
