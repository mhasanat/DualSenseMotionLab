#ifndef LAB_SQUAT_LEG_H
#define LAB_SQUAT_LEG_H

#include "squat_detector.h"

typedef struct {
    bool saw_standing;
    bool crouched;
} SquatLegPose;

uint64_t squat_leg_max_age_ns(const SquatDetector *detector);

/* Update on the sensor owner's thread. Call during stalls to expire old readings.
 * Pass false on focus loss, disable, or disconnect. The next pose requires standing. */
bool squat_leg_update(SquatLegPose *pose, const SquatDetector *detector, bool enabled, uint64_t now);

#endif
