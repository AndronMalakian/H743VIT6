#include "frame_pacer.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    frame_pacer_t pacer;
    const uint32_t start = 0xfff00000U;
    const uint32_t period = 4000000U; /* 480 MHz / 120 FPS, exactly. */
    frame_pacer_init(&pacer, start, period);
    assert(!frame_pacer_due(&pacer, start));
    assert(!frame_pacer_due(&pacer, pacer.deadline - 1U));
    assert(frame_pacer_due(&pacer, pacer.deadline));
    /* Hundreds of DWT counter wraps must not move the presentation grid. */
    for (uint32_t i = 0; i < 300000U; ++i) {
        const uint32_t expected = start + (uint32_t)((uint64_t)(i + 1U) * period);
        assert(pacer.deadline == expected);
        frame_pacer_skip_late(&pacer, expected - 100U);
        assert(pacer.frame == i && pacer.missed == 0);
        frame_pacer_advance(&pacer);
    }
    frame_pacer_init(&pacer, start, period);
    const uint32_t first = pacer.deadline;
    frame_pacer_skip_late(&pacer, first + 3U * period + period / 2U);
    assert(pacer.frame == 4 && pacer.missed == 4);
    assert(pacer.deadline == first + 4U * period);
    assert(!frame_pacer_due(&pacer, first + 3U * period + period / 2U));
    frame_pacer_advance(&pacer);
    assert(pacer.frame == 5 && pacer.deadline == first + 5U * period);
    puts("Frame pacer: absolute deadlines, wrap, no accumulated drift or catch-up bursts OK");
    return 0;
}
