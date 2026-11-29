#include "board.h"
#include "animation.h"
#include "display.h"
#include "frame_pacer.h"
#include "mcu_temperature.h"
#include "usb_video.h"

/* DMA2 cannot access DTCM. Both buffers live in D2 SRAM1 and are fully
 * rendered before first use; .framebuffers is intentionally NOLOAD.
 */
static uint16_t framebuffer[2][DISPLAY_PIXELS]
    __attribute__((section(".framebuffers"), aligned(32)));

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
volatile unsigned display_scene;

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
    frame_pacer_t pacer;
    frame_pacer_init(&pacer, board_cycles(), BOARD_CORE_CLOCK_HZ / ANIMATION_FPS);
    uint32_t previous_submit = 0;
    bool have_submit = false;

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
            if (button) { display_scene ^= 1U; }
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
            ready = display_wait() && usb_video_play(framebuffer[0]);
            in_flight = false;
            have_submit = false;
            fps_frames = 0;
            fps_ms = board_millis();
            pacer.deadline = board_cycles() + pacer.period;
            continue;
        }
        frame_pacer_skip_late(&pacer, board_cycles());
        display_deadline_misses = pacer.missed;
        const uint32_t render_start = board_cycles();
        canvas_t canvas = {.pixels = framebuffer[draw_buffer]};
        /* Pose belongs to the scheduled presentation time, not render duration. */
        animation_render_us(&canvas, pacer.frame * 1000000ULL / ANIMATION_FPS,
                            display_scene, display_fps);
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
        if ((uint32_t)(now_ms - fps_ms) >= 1000U) {
            display_fps = fps_frames * 1000U / (now_ms - fps_ms);
            fps_frames = 0;
            fps_ms = now_ms;
        }

        /* Prepare early, then start each upload on an absolute deadline.
         * Keep DWT running while waiting; WFI may stop the core cycle counter.
         */
        while (!frame_pacer_due(&pacer, board_cycles())) {}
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
        if (!display_present_async(framebuffer[draw_buffer])) {
            ready = false;
            in_flight = false;
            continue;
        }
        in_flight = true;
        draw_buffer ^= 1U;
        frame_pacer_advance(&pacer);
    }
}
