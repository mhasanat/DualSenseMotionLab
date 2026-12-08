#include "guide.h"

#define SECOND 1000000000ULL

static const GuideStep steps[] = {
    {"Stand still", "Hold the controller as you normally would while playing.",
     "cue_baseline", NULL, 4 * SECOND},
    {"Do one squat", "Squat at your own pace and return to standing.",
     "cue_one_squat", "confirmed_one_squat", 0},
    {"Stand still", "Keep holding the controller in the same position.",
     "cue_still_between", NULL, 3 * SECOND},
    {"Do three squats", "Do three squats at your own pace, then return to standing.",
     "cue_three_squats", "confirmed_three_squats", 0},
    {"Tilt the controller", "While standing, tilt up and return to neutral.",
     "cue_controller_tilt", "confirmed_controller_tilt", 0},
};

static const SDL_FRect action = {40.0f, 166.0f, 136.0f, 34.0f};

const GuideStep *guide_step(const Guide *guide)
{
    return guide->index < SDL_arraysize(steps) ? &steps[guide->index] : NULL;
}

bool guide_action_at(float x, float y)
{
    SDL_FPoint point = {x, y};
    return SDL_PointInRectFloat(&point, &action);
}

static void render_action(SDL_Renderer *renderer, const char *label, const char *shortcut)
{
    SDL_SetRenderDrawColor(renderer, 133, 223, 198, 255);
    SDL_RenderFillRect(renderer, &action);
    SDL_SetRenderDrawColor(renderer, 15, 22, 31, 255);
    SDL_RenderDebugText(renderer, action.x + 12, action.y + 13, label);
    SDL_SetRenderDrawColor(renderer, 185, 200, 215, 255);
    SDL_RenderDebugText(renderer, action.x + action.w + 16, action.y + 13, shortcut);
}

void guide_render(SDL_Renderer *renderer, const Guide *guide, bool active, bool ready,
                  bool saved, const char *status, const char *session_path, Uint64 now)
{
    SDL_SetRenderDrawColor(renderer, 15, 22, 31, 255);
    SDL_RenderClear(renderer);
    SDL_SetRenderDrawColor(renderer, 157, 200, 210, 255);
    SDL_RenderDebugText(renderer, 40, 34, "DUALSENSE MOTION LAB    /    GUIDED TAKE");

    const GuideStep *step = guide_step(guide);
    const char *title = "Squats and controller tilt";
    if (active && step)
        title = step->title;
    if (!step && saved)
        title = "Guided take saved";
    SDL_SetRenderDrawColor(renderer, 229, 237, 245, 255);
    SDL_SetRenderScale(renderer, 3, 3);
    SDL_RenderDebugText(renderer, 13, 29, title);
    SDL_SetRenderScale(renderer, 1, 1);

    if (active && step) {
        SDL_SetRenderScale(renderer, 1.5f, 1.5f);
        SDL_RenderDebugText(renderer, 27, 85, step->instruction);
        SDL_SetRenderScale(renderer, 1, 1);
        SDL_SetRenderDrawColor(renderer, 133, 223, 198, 255);
        if (step->duration_ns) {
            Uint64 elapsed = now - guide->started_ns;
            Uint64 left = elapsed < step->duration_ns ? step->duration_ns - elapsed : 0;
            SDL_RenderDebugTextFormat(renderer, 40, 172, "Next prompt in %llu seconds",
                                      (unsigned long long)((left + SECOND - 1) / SECOND));
        } else {
            render_action(renderer, "Done", "Cross or Enter when done");
        }
    } else {
        SDL_RenderDebugText(renderer, 40, 126, status);
        if (!step && saved && session_path) {
            const char *leaf = SDL_strrchr(session_path, '\\');
            SDL_RenderDebugTextFormat(renderer, 40, 148, "Session: %s", leaf ? leaf + 1 : session_path);
        }
        if (ready)
            render_action(renderer, "Start", "Controller Start or Space");
    }

    for (size_t i = 0; i < SDL_arraysize(steps); ++i) {
        if (i <= guide->index && (active || !step))
            SDL_SetRenderDrawColor(renderer, 105, 213, 190, 255);
        else
            SDL_SetRenderDrawColor(renderer, 61, 79, 95, 255);
        SDL_FRect segment = {40.0f + (float)i * 137.0f, 210.0f, 124.0f, 5.0f};
        SDL_RenderFillRect(renderer, &segment);
    }

    SDL_SetRenderDrawColor(renderer, 170, 186, 204, 255);
    if (active)
        SDL_RenderDebugText(renderer, 40, 240, "Recording  |  Controller Start or Esc ends the take early");
    else if (step && ready)
        SDL_RenderDebugText(renderer, 40, 240, "Stand still, one squat, three squats, then one controller tilt.");
    SDL_RenderPresent(renderer);
}
