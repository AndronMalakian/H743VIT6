#include "board.h"
#include "animation.h"
#include "display.h"
#include "frame_pacer.h"
#include "mcu_temperature.h"
#include "tachometer_demo.h"
#include "usb_video.h"

enum { SCENE_HYPERSPACE, SCENE_PLASMA, SCENE_TACHOMETER, SCENE_COUNT };

/* DMA2 cannot access DTCM. Both buffers live in D2 SRAM1 and are fully
 * rendered before first use; .framebuffers is intentionally NOLOAD.
 */
typedef union {
    uint16_t rgb565[DISPLAY_PIXELS];
    tachometer_pixel_t tachometer[DISPLAY_PIXELS];
} frame_buffer_t;

static frame_buffer_t framebuffer[2]
    __attribute__((section(".framebuffers"), aligned(32)));

static bool present_frame(const frame_buffer_t *frame, unsigned scene)
{
#ifdef LCD_TACHOMETER_RGB666
    if (scene == SCENE_TACHOMETER) { return display_present_rgb666_async(frame->tachometer); }
#else
    (void)scene;
#endif
    return display_present_async(frame->rgb565);
}

/* Visible in GDB without adding a serial console to the example. */
volatile uint32_t display_frames;
volatile uint32_t display_errors;
volatile uint32_t display_fps;
volatile uint32_t display_frame_ms;
volatile uint32_t display_render_us;
volatile uint32_t display_transfer_us;
volatile uint32_t display_frame_us;
volatile uint32_t display_submit_interval_us;
volatile uint32_t display_submit_min_us = UINT32_MAX;
volatile uint32_t display_submit_max_us;
volatile uint32_t display_deadline_misses;
volatile unsigned display_scene = SCENE_HYPERSPACE;

int main(void)
{
    board_init();
    mcu_temperature_init();
    animation_init();
    (void)usb_video_init();
    unsigned draw_buffer = 0;
    bool in_flight = false;
    uint32_t transfer_started = 0;
    uint32_t completed_previous = board_cycles();
    bool ready = display_init();
    bool button_previous = false;
    bool button_stable = false;
    uint32_t button_changed_ms = board_millis();
    uint32_t fps_ms = board_millis();
    unsigned fps_frames = 0;
#if ANIMATION_FPS > 0
    frame_pacer_t pacer;
    frame_pacer_init(&pacer, board_cycles(), BOARD_CORE_CLOCK_HZ / ANIMATION_FPS);
#else
    uint32_t previous_render_cycle = board_cycles();
    uint64_t animation_cycles = 0;
    display_deadline_misses = 0;
#endif
    uint32_t previous_submit = 0;
    bool have_submit = false;
    unsigned previous_scene = SCENE_HYPERSPACE;
    uint64_t scene_start_us = 0;

    while (1) {
        const uint32_t started_ms = board_millis();
        const bool button = board_button_pressed();
        if (button != button_previous) {
            button_previous = button;
            button_changed_ms = started_ms;
        }
        if (button != button_stable &&
            (uint32_t)(started_ms - button_changed_ms) >= 40U) {
            button_stable = button;
            if (button) { display_scene = (display_scene + 1U) % SCENE_COUNT; }
        }

        if (!ready) {
            ++display_errors;
            display_backlight(false);
            board_delay_ms(250);
            ready = display_init();
            in_flight = false;
            have_submit = false;
            continue;
        }
        if (usb_video_ready()) {
            ready = display_wait() && usb_video_play(framebuffer[0].rgb565);
            in_flight = false;
            have_submit = false;
            fps_frames = 0;
            fps_ms = board_millis();
#if ANIMATION_FPS > 0
            pacer.deadline = board_cycles() + pacer.period;
#else
            previous_render_cycle = board_cycles();
#endif
            continue;
        }
#if ANIMATION_FPS > 0
        frame_pacer_skip_late(&pacer, board_cycles());
        display_deadline_misses = pacer.missed;
#endif
        const uint32_t render_start = board_cycles();
#if ANIMATION_FPS > 0
        const uint64_t animation_us = pacer.frame * 1000000ULL / ANIMATION_FPS;
#else
        /* Advance from the cycle clock independently of DMA and frame count. */
        animation_cycles += (uint32_t)(render_start - previous_render_cycle);
        previous_render_cycle = render_start;
        const uint64_t animation_us = animation_cycles / (BOARD_CORE_CLOCK_HZ / 1000000U);
#endif
        frame_buffer_t *const frame = &framebuffer[draw_buffer];
        const unsigned scene = display_scene;
        if (scene != previous_scene) {
            scene_start_us = animation_us;
            previous_scene = scene;
        }
        if (scene == SCENE_TACHOMETER) {
            tachometer_demo_render(frame->tachometer, animation_us - scene_start_us, display_fps);
        } else {
            canvas_t canvas = {.pixels = frame->rgb565};
            animation_render_us(&canvas, animation_us, scene, display_fps);
        }
        const uint32_t render_end = board_cycles();
        if (!display_wait()) {
            ready = false;
            in_flight = false;
            continue;
        }
        const uint32_t complete = board_cycles();
        display_render_us = (render_end - render_start) / (BOARD_CORE_CLOCK_HZ / 1000000U);
        if (in_flight) {
            /* Transfer time includes command setup and the overlap with rendering.
             * If rendering exceeds bus time, this becomes an upper bound.
             */
            display_transfer_us = (complete - transfer_started) / (BOARD_CORE_CLOCK_HZ / 1000000U);
            display_frame_us = (complete - completed_previous) / (BOARD_CORE_CLOCK_HZ / 1000000U);
            display_frame_ms = display_frame_us / 1000U;
            ++display_frames;
            ++fps_frames;
            display_backlight(true);
        }
        completed_previous = complete;
        const uint32_t now_ms = board_millis();
        const uint32_t elapsed_ms = now_ms - fps_ms;
        if (elapsed_ms >= 1000U) {
            display_fps = (fps_frames * 1000U + elapsed_ms / 2U) / elapsed_ms;
            fps_frames = 0;
            fps_ms = now_ms;
        }

#if ANIMATION_FPS > 0
        /* Prepare early, then start each upload on an absolute deadline.
         * Keep DWT running while waiting; WFI may stop the core cycle counter.
         */
        while (!frame_pacer_due(&pacer, board_cycles())) {}
#endif
        if (usb_video_ready()) {
            /* The prebuffer may have filled while preparing the local frame. */
            continue;
        }
        transfer_started = board_cycles();
        if (have_submit) {
            const uint32_t interval = (transfer_started - previous_submit) /
                                      (BOARD_CORE_CLOCK_HZ / 1000000U);
            display_submit_interval_us = interval;
            if (interval < display_submit_min_us) { display_submit_min_us = interval; }
            if (interval > display_submit_max_us) { display_submit_max_us = interval; }
        }
        previous_submit = transfer_started;
        have_submit = true;
        if (!present_frame(frame, scene)) {
            ready = false;
            in_flight = false;
            continue;
        }
        in_flight = true;
        draw_buffer ^= 1U;
#if ANIMATION_FPS > 0
        frame_pacer_advance(&pacer);
#endif
    }
}
