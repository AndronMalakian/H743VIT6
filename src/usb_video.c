#include "usb_video.h"
#include "board.h"
#include "frame_pacer.h"

#include <stdatomic.h>
#include <string.h>
#include <libopencm3/cm3/nvic.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/pwr.h>
#include <libopencm3/usb/bos.h>
#include <libopencm3/usb/cdc.h>
#include <libopencm3/usb/usbd.h>
#include <libopencm3/usb/dwc/otg_common.h>
#include "usb_private.h"
#include "usb_dwc_common.h"

enum {
    USB_OUT = 0x01, USB_IN = 0x81, USB_NOTIFY = 0x82, USB_PACKET = 64,
    STATUS_MAGIC = 0x31533348, /* H3S1 */
    VIDEO_WIDTH = 160, VIDEO_HEIGHT = 80, NATIVE_HEIGHT = 128,
    VIDEO_PIXELS = VIDEO_WIDTH * VIDEO_HEIGHT,
    PALETTE_BYTES = 256 * 2, FRAME_BYTES = PALETTE_BYTES + VIDEO_PIXELS,
    HEADER_BYTES = 20, SLOT_COUNT = 6, START_QUEUE = 3, STREAM_TIMEOUT_MS = 500
};

struct video_frame {
    uint32_t generation, sequence, checksum, fps;
    uint16_t size;
    bool native;
    uint8_t data[FRAME_BYTES];
};
static struct video_frame frames[SLOT_COUNT];
static uint8_t control_buffer[128] __attribute__((aligned(4)));
static usbd_device *device;
static struct _usbd_device fs_device;

/* USB interrupt produces complete frames, main consumes them. Release/acquire
 * keeps each buffer owned by exactly one side until its contents are published.
 */
static atomic_uint write_slot, read_slot, generation, last_frame_ms, connected, eof;
static atomic_uint received, shown, dropped, corrupt, underruns, last_sequence;
static unsigned header_count, payload_count, payload_size;
static uint8_t header[HEADER_BYTES];
static bool discard_payload;
static uint32_t status_ms;
static uint32_t crc_table[256];
static struct usb_cdc_line_coding line_coding = {
    .dwDTERate = 115200, .bDataBits = 8
};

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void reset_stream(void)
{
    header_count = 0;
    payload_count = 0;
    discard_payload = false;
    atomic_store(&eof, 0);
    atomic_fetch_add(&generation, 1);
}

static void disconnected(void)
{
    atomic_store(&connected, 0);
    reset_stream();
}

static void receive_packet(usbd_device *dev, uint8_t ep)
{
    uint8_t packet[USB_PACKET] __attribute__((aligned(4)));
    const unsigned length = usbd_ep_read_packet(dev, ep, packet, sizeof(packet));
    if (!atomic_load(&connected)) { return; }
    unsigned pos = 0;
    while (pos < length) {
        if (header_count < HEADER_BYTES) {
            static const uint8_t prefix[] = {'H', '3', 'V'};
            const uint8_t byte = packet[pos++];
            if ((header_count < sizeof(prefix) && byte != prefix[header_count]) ||
                (header_count == sizeof(prefix) && byte != '1' && byte != '2')) {
                header_count = byte == prefix[0] ? 1U : 0U;
                if (header_count) { header[0] = byte; }
                continue;
            }
            header[header_count++] = byte;
            if (header_count < HEADER_BYTES) { continue; }
            const uint32_t fps = read_le32(header + 16);
            const uint32_t size = read_le32(header + 4);
            const bool native = header[3] == '2';
            if (size == 0 && fps == 0 && read_le32(header + 12) == 0) {
                atomic_store(&eof, 1);
                atomic_store(&last_frame_ms, board_millis());
                header_count = 0;
                continue;
            }
            bool valid_size = !native && size == FRAME_BYTES;
#ifdef LCD_EXTERNAL
            if (native) {
                valid_size = size >= PALETTE_BYTES + 2 && size <= FRAME_BYTES &&
                             (LCD_SPI_MHZ >= 30 || fps == 30);
            }
#endif
            if (!valid_size || (fps != 30 && fps != 60)) {
                atomic_fetch_add(&corrupt, 1);
                header_count = 0;
                continue;
            }
            atomic_store(&eof, 0);
            payload_size = size;
            const unsigned slot = atomic_load_explicit(&write_slot, memory_order_relaxed);
            discard_payload = (slot + 1U) % SLOT_COUNT ==
                              atomic_load_explicit(&read_slot, memory_order_acquire);
            if (!discard_payload) {
                frames[slot].generation = atomic_load(&generation);
                frames[slot].sequence = read_le32(header + 8);
                frames[slot].checksum = read_le32(header + 12);
                frames[slot].fps = fps;
                frames[slot].size = size;
                frames[slot].native = native;
            }
        }

        const unsigned remaining = payload_size - payload_count;
        const unsigned available = length - pos;
        const unsigned count = remaining < available ? remaining : available;
        const unsigned slot = atomic_load_explicit(&write_slot, memory_order_relaxed);
        if (!discard_payload) {
            memcpy(frames[slot].data + payload_count, packet + pos, count);
        }
        payload_count += count;
        pos += count;
        if (payload_count == payload_size) {
            atomic_fetch_add(&received, 1);
            atomic_store(&last_frame_ms, board_millis());
            if (discard_payload) {
                atomic_fetch_add(&dropped, 1);
            } else {
                atomic_store_explicit(&write_slot, (slot + 1U) % SLOT_COUNT, memory_order_release);
            }
            header_count = 0;
            payload_count = 0;
        }
    }
}

static unsigned queued(void)
{
    return (atomic_load_explicit(&write_slot, memory_order_acquire) + SLOT_COUNT -
            atomic_load_explicit(&read_slot, memory_order_relaxed)) % SLOT_COUNT;
}

static void status_update(void)
{
    const uint32_t now = board_millis();
    if (!atomic_load(&connected) || now - status_ms < 100U) { return; }
    status_ms = now;
    const uint32_t report[] = {
        STATUS_MAGIC, atomic_load(&received), atomic_load(&shown), atomic_load(&dropped),
        atomic_load(&corrupt), atomic_load(&underruns), atomic_load(&last_sequence), queued(),
        atomic_load(&generation)
    };
    (void)usbd_ep_write_packet(device, USB_IN, report, sizeof(report));
}

static enum usbd_request_return_codes cdc_control(usbd_device *dev,
    struct usb_setup_data *req, uint8_t **data, uint16_t *length,
    usbd_control_complete_callback *complete)
{
    (void)dev;
    (void)complete;
    if (req->wIndex != 0) { return USBD_REQ_NEXT_CALLBACK; }
    switch (req->bRequest) {
    case USB_CDC_REQ_SET_CONTROL_LINE_STATE: {
        const unsigned open = req->wValue & 1U;
        if (open != atomic_load(&connected)) {
            reset_stream();
            atomic_store(&connected, open);
        }
        return USBD_REQ_HANDLED;
    }
    case USB_CDC_REQ_SET_LINE_CODING:
        if (*length != sizeof(line_coding)) { return USBD_REQ_NOTSUPP; }
        memcpy(&line_coding, *data, sizeof(line_coding));
        return USBD_REQ_HANDLED;
    case USB_CDC_REQ_GET_LINE_CODING:
        *data = (uint8_t *)&line_coding;
        if (*length > sizeof(line_coding)) { *length = sizeof(line_coding); }
        return USBD_REQ_HANDLED;
    default:
        return USBD_REQ_NEXT_CALLBACK;
    }
}

static void configure(usbd_device *dev, uint16_t value)
{
    disconnected();
    if (value != 1U) { return; }
    usbd_ep_setup(dev, USB_OUT, USB_ENDPOINT_ATTR_BULK, USB_PACKET, receive_packet);
    usbd_ep_setup(dev, USB_IN, USB_ENDPOINT_ATTR_BULK, USB_PACKET, NULL);
    usbd_ep_setup(dev, USB_NOTIFY, USB_ENDPOINT_ATTR_INTERRUPT, 16, NULL);
    usbd_register_control_callback(dev, USB_REQ_TYPE_CLASS | USB_REQ_TYPE_INTERFACE,
        USB_REQ_TYPE_TYPE | USB_REQ_TYPE_RECIPIENT, cdc_control);
}

static const struct usb_device_descriptor device_desc = {
    .bLength = USB_DT_DEVICE_SIZE, .bDescriptorType = USB_DT_DEVICE,
    .bcdUSB = 0x0200, .bDeviceClass = USB_CLASS_CDC, .bMaxPacketSize0 = USB_PACKET,
    /* pid.codes test pair, for this local prototype. */
    .idVendor = 0x1209, .idProduct = 0x0001, .bcdDevice = 0x0100,
    .iManufacturer = 1, .iProduct = 2, .iSerialNumber = 3, .bNumConfigurations = 1
};

static const struct usb_endpoint_descriptor notify_ep = {
    .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
    .bEndpointAddress = USB_NOTIFY, .bmAttributes = USB_ENDPOINT_ATTR_INTERRUPT,
    .wMaxPacketSize = 16, .bInterval = 16
};

static const struct usb_endpoint_descriptor data_ep[] = {
    {.bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
     .bEndpointAddress = USB_OUT, .bmAttributes = USB_ENDPOINT_ATTR_BULK,
     .wMaxPacketSize = USB_PACKET},
    {.bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
     .bEndpointAddress = USB_IN, .bmAttributes = USB_ENDPOINT_ATTR_BULK,
     .wMaxPacketSize = USB_PACKET}
};

static const struct {
    struct usb_cdc_header_descriptor header;
    struct usb_cdc_call_management_descriptor call;
    struct usb_cdc_acm_descriptor acm;
    struct usb_cdc_union_descriptor association;
} __attribute__((packed)) cdc_implementation = {
    .header = {sizeof(struct usb_cdc_header_descriptor), CS_INTERFACE, USB_CDC_TYPE_HEADER, 0x0110},
    .call = {sizeof(struct usb_cdc_call_management_descriptor), CS_INTERFACE,
             USB_CDC_TYPE_CALL_MANAGEMENT, 0, 1},
    .acm = {sizeof(struct usb_cdc_acm_descriptor), CS_INTERFACE, USB_CDC_TYPE_ACM, 2},
    .association = {sizeof(struct usb_cdc_union_descriptor), CS_INTERFACE,
                    USB_CDC_TYPE_UNION, 0, 1}
};

static const struct usb_interface_descriptor control_iface = {
    .bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE,
    .bInterfaceNumber = 0, .bNumEndpoints = 1, .bInterfaceClass = USB_CLASS_CDC,
    .bInterfaceSubClass = USB_CDC_SUBCLASS_ACM, .bInterfaceProtocol = 0,
    .endpoint = &notify_ep, .extra = &cdc_implementation, .extralen = sizeof(cdc_implementation)
};

static const struct usb_interface_descriptor data_iface = {
    .bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE,
    .bInterfaceNumber = 1, .bNumEndpoints = 2, .bInterfaceClass = USB_CLASS_DATA,
    .endpoint = data_ep
};

static const struct usb_interface interfaces[] = {
    {.num_altsetting = 1, .altsetting = &control_iface},
    {.num_altsetting = 1, .altsetting = &data_iface}
};

static const struct usb_config_descriptor config_desc = {
    .bLength = USB_DT_CONFIGURATION_SIZE, .bDescriptorType = USB_DT_CONFIGURATION,
    .bNumInterfaces = 2, .bConfigurationValue = 1,
    .bmAttributes = 0x80, .bMaxPower = 125, .interface = interfaces
};

#if defined(LCD_EXTERNAL) && LCD_SPI_MHZ >= 30
#define USB_DISPLAY_NAME "H743 Video Display 160x128/60"
#elif defined(LCD_EXTERNAL)
#define USB_DISPLAY_NAME "H743 Video Display 160x128/30"
#else
#define USB_DISPLAY_NAME "H743 Video Display"
#endif
static const char *const strings[] = {"WeAct H743 project", USB_DISPLAY_NAME, "H743-VIDEO"};

#define FS(reg) MMIO32(USB2_OTG_FS_BASE + (reg))
#define FS_RX_WORDS 128U
#define FORCE_B_SESSION_VALID ((1U << 6) | (1U << 7))

static usbd_device *fs_init(void)
{
    /* The board routes PA11/PA12 to OTG2_FS. libopencm3's H7 front end
     * targets OTG1_HS, so use its common DWC engine with the FS base.
     */
    rcc_periph_clock_enable(RCC_GPIOA);
    gpio_mode_setup(GPIOA, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO11 | GPIO12);
    gpio_set_af(GPIOA, GPIO_AF10, GPIO11 | GPIO12);
    gpio_set_output_options(GPIOA, GPIO_OTYPE_PP, GPIO_OSPEED_100MHZ, GPIO11 | GPIO12);
    RCC_D2CCIP2R = (RCC_D2CCIP2R & ~(RCC_D2CCIP2R_USBSEL_MASK << RCC_D2CCIP2R_USBSEL_SHIFT)) |
                  (RCC_D2CCIP2R_USBSEL_PLL1Q << RCC_D2CCIP2R_USBSEL_SHIFT);
    PWR_CR3 |= PWR_CR3_USB33DEN;
    uint32_t start = board_millis();
    while (!(PWR_CR3 & PWR_CR3_USB33RDY)) {
        if (board_millis() - start > 25U) { return NULL; }
    }
    rcc_periph_clock_enable(RCC_USB2OTGHS);
    rcc_periph_reset_pulse(RST_USB2OTGRST);
    FS(OTG_GUSBCFG) |= OTG_GUSBCFG_PHYSEL;
    start = board_millis();
    while (!(FS(OTG_GRSTCTL) & OTG_GRSTCTL_AHBIDL)) {
        if (board_millis() - start > 25U) { return NULL; }
    }
    FS(OTG_GRSTCTL) |= OTG_GRSTCTL_CSRST;
    while (FS(OTG_GRSTCTL) & OTG_GRSTCTL_CSRST) {
        if (board_millis() - start > 25U) { return NULL; }
    }

    FS(OTG_DCTL) |= OTG_DCTL_SDIS;
    FS(OTG_GUSBCFG) = (FS(OTG_GUSBCFG) & ~(OTG_GUSBCFG_FHMOD | OTG_GUSBCFG_TRDT_MASK)) |
                     OTG_GUSBCFG_FDMOD | (6U << 10);
    /* Force device mode has a settling delay before attaching D+. */
    board_delay_ms(30);
    FS(OTG_GCCFG) = (FS(OTG_GCCFG) & ~OTG_GCCFG_VBDEN) | OTG_GCCFG_PWRDWN;
    /* The WeAct USB-C data connector uses no PA9 VBUS sense. */
    FS(OTG_GOTGCTL) |= FORCE_B_SESSION_VALID;
    FS(OTG_DCFG) = (FS(OTG_DCFG) & ~(OTG_DCFG_DSPD | OTG_DCFG_DAD)) | OTG_DCFG_DSPD;
    FS(OTG_PCGCCTL) = 0;
    FS(OTG_GRXFSIZ) = FS_RX_WORDS;
    FS(OTG_GINTSTS) = UINT32_MAX;
    FS(OTG_GINTMSK) = OTG_GINTMSK_USBRST | OTG_GINTMSK_ENUMDNEM | OTG_GINTMSK_RXFLVLM |
                     OTG_GINTMSK_IEPINT | OTG_GINTMSK_OEPINT | OTG_GINTMSK_SOFM;
    FS(OTG_DAINTMSK) = 0x00ff00ffU;
    FS(OTG_DIEPMSK) = OTG_DIEPMSK_XFRCM;
    FS(OTG_DOEPMSK) = OTG_DOEPMSK_STUPM | OTG_DOEPMSK_XFRCM;
    FS(OTG_GAHBCFG) |= OTG_GAHBCFG_GINT;
    return &fs_device;
}

/* usbd_init expects an initialized driver, with no failure path. */
static usbd_device *fs_get_device(void) { return &fs_device; }

static const struct _usbd_driver usb_fs_driver = {
    .init = fs_get_device, .set_address = dwc_set_address, .ep_setup = dwc_ep_setup,
    .ep_reset = dwc_endpoints_reset, .ep_stall_set = dwc_ep_stall_set,
    .ep_stall_get = dwc_ep_stall_get, .ep_nak_set = dwc_ep_nak_set,
    .ep_write_packet = dwc_ep_write_packet, .ep_read_packet = dwc_ep_read_packet,
    .poll = dwc_poll, .disconnect = dwc_disconnect,
    .base_address = USB2_OTG_FS_BASE, .set_address_before_status = true,
    .rx_fifo_size = FS_RX_WORDS
};

void otg_fs_isr(void);
void otg_fs_isr(void)
{
    usbd_poll(device);
}

bool usb_video_init(void)
{
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t crc = i;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
        }
        crc_table[i] = crc;
    }
    if (!fs_init()) { return false; }
    device = usbd_init(&usb_fs_driver, &device_desc, &config_desc, strings, 3,
                       control_buffer, sizeof(control_buffer));
    usbd_register_set_config_callback(device, configure);
    usbd_register_reset_callback(device, disconnected);
    usbd_register_sof_callback(device, status_update);
    nvic_set_priority(NVIC_OTG_FS_IRQ, 0x40);
    nvic_enable_irq(NVIC_OTG_FS_IRQ);
    usbd_disconnect(device, false);
    return true;
}

static void release_frame(unsigned slot)
{
    atomic_store_explicit(&read_slot, (slot + 1U) % SLOT_COUNT, memory_order_release);
}

static unsigned current_queue(void)
{
    const unsigned active_generation = atomic_load(&generation);
    while (queued() != 0U) {
        const unsigned slot = atomic_load_explicit(&read_slot, memory_order_relaxed);
        if (frames[slot].generation == active_generation) { break; }
        release_frame(slot);
    }
    return queued();
}

static bool stream_active(void)
{
    return atomic_load(&connected) &&
           board_millis() - atomic_load(&last_frame_ms) < STREAM_TIMEOUT_MS;
}

bool usb_video_ready(void)
{
    const unsigned count = current_queue();
    return stream_active() && (count >= START_QUEUE || (count != 0U && atomic_load(&eof)));
}

static bool decode(const struct video_frame *frame, uint16_t *pixels)
{
    uint32_t crc = UINT32_MAX;
    for (unsigned i = 0; i < frame->size; ++i) {
        crc = (crc >> 8) ^ crc_table[(crc ^ frame->data[i]) & 255U];
    }
    if (~crc != frame->checksum) { return false; }
    uint16_t palette[256];
    for (unsigned i = 0; i < 256; ++i) {
        palette[i] = (uint16_t)(frame->data[i * 2U] | ((uint16_t)frame->data[i * 2U + 1U] << 8));
    }
    const uint8_t *input = frame->data + PALETTE_BYTES;
    if (!frame->native) {
        for (unsigned i = 0; i < VIDEO_PIXELS; ++i) {
            pixels[i] = palette[input[i]];
        }
        return true;
    }
    /* H3V2 uses 1–128 palette indices per block. The high bit marks a run. */
    const uint8_t *end = frame->data + frame->size;
    unsigned remaining = VIDEO_WIDTH * NATIVE_HEIGHT;
    while (input < end) {
        const uint8_t control = *input++;
        const unsigned count = (control & 127U) + 1U;
        if (count > remaining) { return false; }
        remaining -= count;
        if ((control & 128U) != 0U) {
            if (input == end) { return false; }
            const uint16_t pixel = palette[*input++];
            for (unsigned i = 0; i < count; ++i) { *pixels++ = pixel; }
        } else {
            if ((unsigned)(end - input) < count) { return false; }
            for (unsigned i = 0; i < count; ++i) { *pixels++ = palette[*input++]; }
        }
    }
    return remaining == 0U;
}

bool usb_video_play(uint16_t buffer[DISPLAY_PIXELS])
{
    const unsigned screen_width = display_width(), screen_height = display_height();
    if (screen_width != VIDEO_WIDTH || screen_height < VIDEO_HEIGHT) { return false; }
    const unsigned y = (screen_height - VIDEO_HEIGHT) / 2U;
    const unsigned bottom = y + VIDEO_HEIGHT;
    const unsigned bottom_height = screen_height - bottom;
    bool margins_clear = bottom_height == 0U;
    frame_pacer_t pacer;
    const unsigned stream = atomic_load(&generation);
    const unsigned first = atomic_load_explicit(&read_slot, memory_order_relaxed);
    frame_pacer_init(&pacer, board_cycles(), BOARD_CORE_CLOCK_HZ / frames[first].fps);
    pacer.deadline -= pacer.period; /* Prebuffer is full, present immediately. */
    while (stream_active() && stream == atomic_load(&generation)) {
        frame_pacer_skip_late(&pacer, board_cycles());
        while (!frame_pacer_due(&pacer, board_cycles())) {}
        frame_pacer_advance(&pacer);
        const unsigned available = current_queue();
        if (available == 0U) {
            if (!atomic_load(&eof)) { atomic_fetch_add(&underruns, 1); }
            continue;
        }
        /* A small phase correction compensates for independent PC/MCU clocks
         * over long streams. Vary a frame period by at most 0.1 ms.
         */
        if (!atomic_load(&eof)) {
            const unsigned trim = BOARD_CORE_CLOCK_HZ / 10000U;
            if (available == 1U) { pacer.deadline += trim; }
            else if (available >= SLOT_COUNT - 2U) { pacer.deadline -= trim; }
        }
        const unsigned slot = atomic_load_explicit(&read_slot, memory_order_relaxed);
        const struct video_frame *frame = &frames[slot];
        if (frame->generation != stream) { break; }
        const unsigned sequence = frame->sequence;
        const bool native = frame->native;
        const bool valid = (!native || screen_height == NATIVE_HEIGHT) && decode(frame, buffer);
        release_frame(slot);
        if (!valid) {
            atomic_fetch_add(&corrupt, 1);
            continue;
        }
        if (!native && !margins_clear) {
            /* Use the part of the DMA buffer beyond the packed video image. */
            uint16_t *const margin = buffer + VIDEO_PIXELS;
            memset(margin, 0, VIDEO_WIDTH * bottom_height * sizeof(*margin));
            if ((y != 0U && !display_present_region_async(0, 0, VIDEO_WIDTH, y, margin)) ||
                !display_present_region_async(0, bottom, VIDEO_WIDTH, bottom_height, margin) ||
                !display_wait()) {
                return false;
            }
            margins_clear = true;
        } else if (native) {
            margins_clear = false;
        }
        if (stream != atomic_load(&generation)) { break; }
        if (!display_present_region_async(0, native ? 0U : y, VIDEO_WIDTH,
                                          native ? NATIVE_HEIGHT : VIDEO_HEIGHT, buffer) ||
            !display_wait()) {
            return false;
        }
        display_backlight(true);
        atomic_store(&last_sequence, sequence);
        atomic_fetch_add(&shown, 1);
    }
    return true;
}
