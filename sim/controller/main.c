// Zephyr controller with an Apollo-compatible SPI front end. The virtual
// mailbox carries complete packets across the two simulated CPUs.
#include <zephyr/kernel.h>
#include <zephyr/version.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/buf.h>
#include <zephyr/bluetooth/hci_raw.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/byteorder.h>
#include <nrfx.h>

#define PORT ((volatile uint32_t *)0x60000000)
enum { SESSION, READY, LENGTH, DATA, COMMIT };
static K_FIFO_DEFINE(events);
static bool hello, running;

static void transmit(const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        PORT[DATA] = data[i];
    }
    PORT[COMMIT] = len;
}

// hal_ambiq/components/bluetooth/am_devices_cooper.h, SBL v2 messages.
// Report this controller's actual version and ID. No writable image slot.
static void boot(const uint8_t *p, size_t len)
{
    if (len < 8 || sys_get_le16(p + 6) != len || sys_get_le32(p) != ~crc32_ieee(p + 4, len - 4)) {
        printk("Invalid SBL frame\n");
        return;
    }
    uint16_t type = sys_get_le16(p + 4);
    uint32_t reply[8] = {0};
    if (type == 0 && len == 8) {
        hello = true;
        reply[1] = 1;
        reply[2] = KERNELVERSION;
        reply[5] = 0xffffff00;
        reply[6] = NRF_FICR->DEVICEID[0];
        reply[7] = NRF_FICR->DEVICEID[1];
    } else {
        reply[1] = 7;
        reply[2] = type;
        if (type == 4 && hello && len == 12) {
            running = bt_enable_raw(&events) == 0;
            reply[3] = !running;
            printk("Zephyr raw controller started %d\n", running);
        } else {
            reply[3] = 1;
            printk("Rejected SBL operation %u\n", type);
        }
    }
    reply[1] |= sizeof(reply) << 16;
    reply[0] = ~crc32_ieee((uint8_t *)&reply[1], sizeof(reply) - 4);
    transmit((uint8_t *)reply, sizeof(reply));
}

// The Apollo driver sets these four sleep parameters before HCI Reset.
// Apply them to mailbox polling. Nordic's own radio clock runs independently.
struct sleep_config {
    uint16_t poll_us, drift_ppm, ext_us, osc_us;
};
static struct sleep_config staged, active;

static uint8_t configure(const uint8_t *p, size_t len)
{
    if (len != 240 || memcmp(p, "NVDS", 4)) {
        return BT_HCI_ERR_INVALID_PARAM;
    }
    struct sleep_config next = {0};
    size_t i = 4;
    while (i < len && p[i]) {
        if (len - i < 5 || p[i+1] != 6 || p[i+2] != 2) {
            return BT_HCI_ERR_INVALID_PARAM;
        }
        uint16_t v = sys_get_le16(p + i + 3);
        switch (p[i]) {
        case 0x2e: next.poll_us = v; break;
        case 0x07: next.drift_ppm = v; break;
        case 0x0d: next.ext_us = v; break;
        case 0x0e: next.osc_us = v; break;
        default: return BT_HCI_ERR_UNSUPP_FEATURE_PARAM_VAL;
        }
        i += 5;
    }
    while (i < len) {
        if (p[i++]) return BT_HCI_ERR_INVALID_PARAM;
    }
    if (!next.poll_us || !next.ext_us || !next.osc_us || next.drift_ppm > 500) {
        return BT_HCI_ERR_INVALID_PARAM;
    }
    staged = next;
    return 0;
}

static void receive(uint8_t *packet, size_t len)
{
    if (!running) {
        boot(packet, len);
        return;
    }
    if (packet[0] == BT_HCI_H4_CMD && len >= 4 && sys_get_le16(packet + 1) == 0xfc77) {
        uint8_t status = packet[3] == len - 4 ? configure(packet + 4, len - 4) : BT_HCI_ERR_INVALID_PARAM;
        struct net_buf *evt = bt_buf_get_rx(BT_BUF_EVT, K_FOREVER);
        net_buf_add_u8(evt, BT_HCI_EVT_CMD_COMPLETE);
        net_buf_add_u8(evt, sizeof(struct bt_hci_evt_cmd_complete) + 1);
        net_buf_add_u8(evt, 1);
        net_buf_add_mem(evt, packet + 1, 2);
        net_buf_add_u8(evt, status);
        k_fifo_put(&events, evt);
        return;
    }
    struct net_buf *buf = bt_buf_get_tx(bt_buf_type_from_h4(packet[0], BT_BUF_OUT),
                                        K_NO_WAIT, packet + 1, len - 1);
    if (!buf || bt_send(buf)) {
        if (buf) net_buf_unref(buf);
        printk("Controller send failed\n");
    }
}

int main(void)
{
    uint8_t packet[524];
    uint32_t session = 0;
    for (;;) {
        uint32_t current = PORT[SESSION];
        if (session && current != session) {
            NVIC_SystemReset();
        }
        if (!current) {
            k_msleep(1);
            continue;
        }
        if (!session) {
            session = current;
            PORT[READY] = session;
        }
        size_t len = PORT[LENGTH];
        if (len) {
            __ASSERT_NO_MSG(len <= sizeof(packet));
            for (size_t i = 0; i < len; ++i) packet[i] = PORT[DATA];
            receive(packet, len);
        }
        struct net_buf *evt;
        while ((evt = k_fifo_get(&events, K_NO_WAIT))) {
            if (evt->len == 7 && evt->data[0] == BT_HCI_H4_EVT &&
                evt->data[1] == BT_HCI_EVT_CMD_COMPLETE &&
                sys_get_le16(evt->data + 4) == BT_HCI_OP_RESET && evt->data[6] == 0) {
                active = staged;
                printk("HCI reset, NVDS interval %u us\n", active.poll_us);
            }
            transmit(evt->data, evt->len);
            net_buf_unref(evt);
        }
        uint32_t sleep_us = 1000;
        if (active.poll_us) {
            uint32_t budget = MIN(active.ext_us, active.osc_us);
            sleep_us = MIN(active.poll_us, budget - DIV_ROUND_UP(budget * active.drift_ppm, 1000000));
        }
        k_usleep(sleep_us);
    }
}
