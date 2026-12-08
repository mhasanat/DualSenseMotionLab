#include "squat_leg.h"

uint64_t squat_leg_max_age_ns(const SquatDetector *d)
{
    return (uint64_t)(d->config.max_gap_s * (double)SQUAT_SECOND);
}

bool squat_leg_update(SquatLegPose *pose, const SquatDetector *d, bool enabled, uint64_t now)
{
    if (!enabled || !d->config.peak_assist || !d->frames || d->phase == CALIBRATING ||
        now < d->last_host || now - d->last_host > squat_leg_max_age_ns(d)) {
        *pose = (SquatLegPose){0};
    } else if (d->phase == STANDING) {
        *pose = (SquatLegPose){.saw_standing = true};
    } else if (pose->saw_standing && d->phase == BOTTOM && !pose->crouched) {
        const SquatIntegral *motion = &d->pulse.motion;
        // Estimate travel with zero velocity at the bottom to reduce drift before latching.
        double drop = 0.5 * motion->velocity * motion->seconds - motion->position;
        pose->crouched = d->pulse.hold_at || (d->pulse.rotation_peak <= d->config.hold_gyro_max &&
            motion->seconds >= d->config.min_leg_s && drop >= d->config.min_drop);
    }
    return pose->crouched;
}
