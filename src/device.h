#ifndef LAB_DEVICE_H
#define LAB_DEVICE_H

#include <SDL3/SDL.h>

void motion_device_hints(void);
SDL_Gamepad *motion_device_open(SDL_JoystickID requested, char *status, size_t status_size);

#endif
