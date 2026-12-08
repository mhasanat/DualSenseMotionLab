#ifndef LAB_RECOMP_KEYS_H
#define LAB_RECOMP_KEYS_H

#include <stdbool.h>

typedef struct {
    void *foreground_window;
    unsigned long foreground_process;
    bool foreground_is_game;
    bool key_down;
} RecompKeys;

bool recomp_in_foreground(RecompKeys *keys);
bool recomp_set_squat_key(RecompKeys *keys, bool down);

#endif
