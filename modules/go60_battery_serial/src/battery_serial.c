/*
 * Go60 dongle: report both halves' battery levels over a USB serial port.
 *
 * The dongle is the split central, so with
 * CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_FETCHING it already receives each
 * half's BLE Battery Service level as zmk_peripheral_battery_state_changed
 * events. Nothing forwards those to the host over USB, so this module keeps the
 * last level per peripheral slot and prints them on a dedicated CDC ACM port
 * (go60_battery_uart in the shield overlay) whenever the host sends any byte:
 *
 *     GO60BAT 1 0:L:85 1:R:72
 *
 * <slot>:<side>:<percent>. Peripheral slots are assigned in bonding order, not
 * by side, so the side is learned from key presses: each half sends combined
 * matrix positions, and the matrix transform says which column (and so which
 * half) a position belongs to. Until a key on a half has been pressed the side
 * is "?"; with two peripherals one known side implies the other.
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <stdio.h>

#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/position_state_changed.h>

#define UART_NODE DT_NODELABEL(go60_battery_uart)
#define TRANSFORM_NODE DT_NODELABEL(matrix_transform0)

BUILD_ASSERT(DT_NODE_EXISTS(UART_NODE),
             "go60_battery_serial needs a go60_battery_uart CDC ACM node in the overlay");
BUILD_ASSERT(DT_NODE_HAS_PROP(TRANSFORM_NODE, map),
             "go60_battery_serial needs the matrix_transform0 node to map keys to halves");

#define NUM_PERIPHERALS CONFIG_ZMK_SPLIT_BLE_CENTRAL_PERIPHERALS

/* RC(row, col) encodes (row << 8) + col; left half owns the lower columns. */
static const uint32_t transform_map[] = DT_PROP(TRANSFORM_NODE, map);
#define SPLIT_COLUMN (DT_PROP(TRANSFORM_NODE, columns) / 2)

static const struct device *const uart_dev = DEVICE_DT_GET(UART_NODE);

/* Only touched from the system work queue (ZMK event handlers and report_work). */
static uint8_t levels[NUM_PERIPHERALS];
static bool have_level[NUM_PERIPHERALS];
static char sides[NUM_PERIPHERALS];

static char side_for(uint8_t slot) {
    if (sides[slot] != '?') {
        return sides[slot];
    }
#if NUM_PERIPHERALS == 2
    char other = sides[1 - slot];
    if (other == 'L') {
        return 'R';
    }
    if (other == 'R') {
        return 'L';
    }
#endif
    return '?';
}

static void report_work_cb(struct k_work *work) {
    char line[16 + NUM_PERIPHERALS * 12];
    int len = snprintf(line, sizeof(line), "GO60BAT 1");

    for (uint8_t i = 0; i < NUM_PERIPHERALS && len < (int)sizeof(line); i++) {
        if (have_level[i]) {
            len += snprintf(line + len, sizeof(line) - len, " %u:%c:%u", i, side_for(i),
                            levels[i]);
        } else {
            len += snprintf(line + len, sizeof(line) - len, " %u:%c:-", i, side_for(i));
        }
    }
    len = MIN(len, (int)sizeof(line) - 3);
    line[len++] = '\r';
    line[len++] = '\n';

    for (int i = 0; i < len; i++) {
        uart_poll_out(uart_dev, line[i]);
    }
}

static K_WORK_DEFINE(report_work, report_work_cb);

static int battery_serial_listener(const zmk_event_t *eh) {
    const struct zmk_peripheral_battery_state_changed *batt =
        as_zmk_peripheral_battery_state_changed(eh);
    if (batt != NULL) {
        if (batt->source < NUM_PERIPHERALS) {
            /* The central raises level 0 when a peripheral disconnects. */
            levels[batt->source] = batt->state_of_charge;
            have_level[batt->source] = batt->state_of_charge > 0;
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_position_state_changed *pos = as_zmk_position_state_changed(eh);
    if (pos != NULL && pos->source < NUM_PERIPHERALS && pos->position < ARRAY_SIZE(transform_map)) {
        uint8_t column = transform_map[pos->position] & 0xFF;
        sides[pos->source] = column < SPLIT_COLUMN ? 'L' : 'R';
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(go60_battery_serial, battery_serial_listener);
ZMK_SUBSCRIPTION(go60_battery_serial, zmk_peripheral_battery_state_changed);
ZMK_SUBSCRIPTION(go60_battery_serial, zmk_position_state_changed);

/* CDC ACM runs this callback from the USB work queue; hand off to the system one. */
static void uart_cb(const struct device *dev, void *user_data) {
    ARG_UNUSED(user_data);
    bool requested = false;

    while (uart_irq_update(dev) && uart_irq_rx_ready(dev)) {
        uint8_t buf[16];
        if (uart_fifo_read(dev, buf, sizeof(buf)) <= 0) {
            break;
        }
        requested = true;
    }

    if (requested) {
        k_work_submit(&report_work);
    }
}

static int battery_serial_init(void) {
    for (int i = 0; i < NUM_PERIPHERALS; i++) {
        sides[i] = '?';
    }

    if (!device_is_ready(uart_dev)) {
        return -ENODEV;
    }

    uart_irq_callback_set(uart_dev, uart_cb);
    uart_irq_rx_enable(uart_dev);
    return 0;
}

SYS_INIT(battery_serial_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
