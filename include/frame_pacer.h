#ifndef FRAME_PACER_H
#define FRAME_PACER_H

#include <stdbool.h>
#include <stdint.h>

/* Deadlines use unsigned wrapping CPU cycles, always less than INT32_MAX ahead.
 * Advance from the previous deadline, never from the completion time: no drift.
 */
typedef struct {
    uint32_t period;
    uint32_t deadline;
    uint32_t missed;
    uint64_t frame;
} frame_pacer_t;

static inline void frame_pacer_init(frame_pacer_t *pacer, uint32_t now, uint32_t period)
{
    *pacer = (frame_pacer_t){.period = period, .deadline = now + period};
}

static inline bool frame_pacer_due(const frame_pacer_t *pacer, uint32_t now)
{
    return (int32_t)(now - pacer->deadline) >= 0;
}

static inline void frame_pacer_skip_late(frame_pacer_t *pacer, uint32_t now)
{
    const int32_t late = (int32_t)(now - pacer->deadline);
    if (late >= (int32_t)pacer->period) {
        const uint32_t skipped = (uint32_t)late / pacer->period + 1U;
        pacer->deadline += skipped * pacer->period;
        pacer->frame += skipped;
        pacer->missed += skipped;
    }
}

static inline void frame_pacer_advance(frame_pacer_t *pacer)
{
    pacer->deadline += pacer->period;
    ++pacer->frame;
}

#endif
