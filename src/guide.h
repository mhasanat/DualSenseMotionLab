#ifndef LAB_GUIDE_H
#define LAB_GUIDE_H

#include <SDL3/SDL.h>

typedef struct {
    const char *title;
    const char *instruction;
    const char *cue;
    const char *confirmation;
    Uint64 duration_ns;
} GuideStep;

typedef struct {
    size_t index;
    Uint64 started_ns;
} Guide;

const GuideStep *guide_step(const Guide *guide);
bool guide_action_at(float x, float y);
void guide_render(SDL_Renderer *renderer, const Guide *guide, bool active, bool ready,
                  bool saved, const char *status, const char *session_path, Uint64 now);

#endif
