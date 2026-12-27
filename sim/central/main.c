// Zephyr central for the published Loop0 protocol v7. All handles are discovered.
#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>

#define LOOP_UUID(id) BT_UUID_INIT_128(BT_UUID_128_ENCODE(id, 0x6c6f, 0x6f70, 0x3063, 0x6f6d6d6f6e31))
static const struct bt_uuid_128 service = LOOP_UUID(0x4c500001);
static const struct bt_uuid_128 command = LOOP_UUID(0x4c500002);
static const struct bt_uuid_128 event = LOOP_UUID(0x4c500003);
static const struct bt_uuid *const ccc = BT_UUID_GATT_CCC;
static struct bt_conn *peer;
static struct bt_gatt_discover_params discover;
static struct bt_gatt_subscribe_params subscription;
static struct bt_gatt_write_params write_params;
static struct bt_gatt_exchange_params exchange;
// Commands and status codes from Loop0 firmware/core/lp0_protocol.h.
enum { GET_INFO = 1, SET_TIME, STREAM, ECG_START, LOG_INFO = 8, RAW_INFO = 12, SPO2_START = 16 };
enum { OK, BAD_FRAME, UNKNOWN, BAD_ARGUMENT, REFUSED_CHARGING, NO_SENSOR };
#define TEST_EPOCH 1700000000U

struct test_case {
    uint8_t command, status, response_bytes, payload_bytes, payload[6];
};

static const struct test_case tests[] = {
    {GET_INFO, BAD_FRAME},
    {GET_INFO, OK, 17},
    {RAW_INFO, NO_SENSOR},
    {LOG_INFO, OK, 8},
    {ECG_START, REFUSED_CHARGING, 0, 1, {5}},
    {SPO2_START, REFUSED_CHARGING},
    {STREAM, BAD_ARGUMENT, 0, 1, {0x80}},
    {SET_TIME, OK, 0, 6}, // little-endian epoch and UTC offset zero
    {STREAM, OK, 0, 1, {1}}, // LP0_STREAM_VITALS
};
static uint8_t request[11];
static uint16_t cmd_handle;
static bool connecting;
static K_SEM_DEFINE(response, 0, 1);
static K_SEM_DEFINE(write_done, 0, 1);
static K_SEM_DEFINE(subscribed_ok, 0, 1);
static K_SEM_DEFINE(vitals, 0, 1);

static void check(const char *operation, int rc)
{
    if (rc) printk("FAIL %s %d\n", operation, rc);
}

static void written(struct bt_conn *conn, uint8_t err, struct bt_gatt_write_params *params)
{
    check("write", err);
    if (!err) k_sem_give(&write_done);
}

static void send_request(uint8_t seq)
{
    const struct test_case *test = &tests[seq - 1];
    request[0] = test->command;
    request[1] = seq;
    request[2] = test->payload_bytes;
    memcpy(request + 3, test->payload, test->payload_bytes);
    if (test->command == SET_TIME) sys_put_le32(TEST_EPOCH, request + 3);
    size_t n = 3 + test->payload_bytes;
    uint16_t crc = crc16_itu_t(0xffff, request, n);
    sys_put_le16(test->status == BAD_FRAME ? crc ^ 1 : crc, request + n);
    write_params.func = written;
    write_params.handle = cmd_handle;
    write_params.data = request;
    write_params.length = n + 2;
    check("command write", bt_gatt_write(peer, &write_params));
    k_sem_take(&write_done, K_FOREVER);
    k_sem_take(&response, K_FOREVER);
}

static uint8_t notified(struct bt_conn *conn, struct bt_gatt_subscribe_params *params,
                        const void *data, uint16_t len)
{
    const uint8_t *p = data;
    if (!data || len < 6 || p[2] != len - 5 ||
        sys_get_le16(p + len - 2) != crc16_itu_t(0xffff, p, len - 2) ||
        bt_conn_get_security(conn) < BT_SECURITY_L2) {
        printk("FAIL invalid notification\n");
        return BT_GATT_ITER_STOP;
    }
    if (p[0] == 0x20 && len == 22 && request[1] == ARRAY_SIZE(tests)) {
        static uint32_t last;
        uint32_t now = sys_get_le32(p + 3);
        if (now - TEST_EPOCH > 12 || now < last) {
            printk("FAIL vitals timestamp %u\n", now);
            return BT_GATT_ITER_STOP;
        }
        printk("Vitals notification battery %u flags 0x%02x\n", p[18], p[19]);
        if (last && now > last) k_sem_give(&vitals);
        last = now;
        return BT_GATT_ITER_CONTINUE;
    }
    if (p[0] != (request[0] | 0x80) || p[1] != request[1] ||
        !p[1] || p[1] > ARRAY_SIZE(tests)) {
        printk("FAIL unexpected command or sequence\n");
        return BT_GATT_ITER_STOP;
    }
    const struct test_case *test = &tests[p[1] - 1];
    if (len != 6 + test->response_bytes || p[3] != test->status) {
        printk("FAIL command %u length %u status %u\n", test->command, len, p[3]);
        return BT_GATT_ITER_STOP;
    }
    switch (test->command) {
    case GET_INFO:
        if (p[3] == BAD_FRAME) {
            printk("Band rejected bad CRC\n");
        } else {
            printk("GET_INFO v%u firmware %u.%u flags 0x%02x battery %u uptime %u log %u\n",
                   p[4], p[5], p[6], p[7], p[8], sys_get_le32(p + 9), sys_get_le32(p + 13));
        }
        break;
    case LOG_INFO:
        printk("LOG_INFO first %u next %u\n", sys_get_le32(p + 4), sys_get_le32(p + 8));
        break;
    case RAW_INFO:
        printk("RAW_INFO unavailable (NO_SENSOR)\n");
        break;
    case ECG_START:
    case SPO2_START:
        printk("%s refused while charging\n", test->command == ECG_START ? "ECG" : "SpO2");
        break;
    case STREAM:
        printk("%s\n", p[3] == OK ? "Streaming enabled" : "Invalid stream mask rejected");
        break;
    case SET_TIME:
        printk("SET_TIME accepted\n");
        break;
    }
    k_sem_give(&response);
    return BT_GATT_ITER_CONTINUE;
}

static void subscribed(struct bt_conn *conn, uint8_t err, struct bt_gatt_subscribe_params *params)
{
    if (err) {
        check("subscribe", err);
        return;
    }
    k_sem_give(&subscribed_ok);
}

static uint8_t found(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                     struct bt_gatt_discover_params *params)
{
    if (!attr) {
        printk("FAIL missing Loop0 attribute\n");
        return BT_GATT_ITER_STOP;
    }
    params->start_handle = attr->handle + 1;
    if (params->type == BT_GATT_DISCOVER_PRIMARY) {
        const struct bt_gatt_service_val *svc = attr->user_data;
        params->end_handle = svc->end_handle;
        params->type = BT_GATT_DISCOVER_CHARACTERISTIC;
        params->uuid = &command.uuid;
    } else if (params->uuid == &command.uuid) {
        cmd_handle = bt_gatt_attr_value_handle(attr);
        params->uuid = &event.uuid;
    } else if (params->uuid == &event.uuid) {
        subscription.value_handle = bt_gatt_attr_value_handle(attr);
        params->start_handle = subscription.value_handle + 1;
        params->type = BT_GATT_DISCOVER_DESCRIPTOR;
        params->uuid = ccc;
    } else {
        subscription.ccc_handle = attr->handle;
        subscription.value = BT_GATT_CCC_NOTIFY;
        subscription.min_security = BT_SECURITY_L2;
        subscription.subscribe = subscribed;
        subscription.notify = notified;
        check("subscribe", bt_gatt_subscribe(conn, &subscription));
        return BT_GATT_ITER_STOP;
    }
    check("discover", bt_gatt_discover(conn, params));
    return BT_GATT_ITER_STOP;
}

static void exchanged(struct bt_conn *conn, uint8_t err, struct bt_gatt_exchange_params *params)
{
    uint16_t mtu = bt_gatt_get_mtu(conn);
    printk("ATT MTU %u\n", mtu);
    if (err || mtu < 26) {
        printk("FAIL MTU for 23-byte notification\n");
        return;
    }
    discover.uuid = &service.uuid;
    discover.type = BT_GATT_DISCOVER_PRIMARY;
    discover.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
    discover.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
    discover.func = found;
    check("discover service", bt_gatt_discover(conn, &discover));
}

static void secure(struct bt_conn *conn, bt_security_t level, enum bt_security_err err)
{
    if (err || level < BT_SECURITY_L2) {
        printk("FAIL security %d\n", err);
        return;
    }
    printk("Encrypted link level %u\n", level);
    exchange.func = exchanged;
    check("MTU", bt_gatt_exchange_mtu(conn, &exchange));
}

static void connected(struct bt_conn *conn, uint8_t err)
{
    if (err) {
        check("connect", err);
        return;
    }
    check("security", bt_conn_set_security(conn, BT_SECURITY_L2));
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
    printk("FAIL disconnected %u\n", reason);
}

BT_CONN_CB_DEFINE(callbacks) = {
    .connected = connected,
    .disconnected = disconnected,
    .security_changed = secure,
};

static bool field(struct bt_data *data, void *match)
{
    if (data->type == BT_DATA_UUID128_ALL && data->data_len == sizeof(service.val) &&
        !memcmp(data->data, service.val, sizeof(service.val))) {
        *(bool *)match = true;
        return false;
    }
    return true;
}

static void scan(const bt_addr_le_t *addr, int8_t rssi, uint8_t type, struct net_buf_simple *ad)
{
    bool match = false;
    if (connecting || type != BT_GAP_ADV_TYPE_ADV_IND) return;
    bt_data_parse(ad, field, &match);
    if (!match) return;
    connecting = true;
    printk("Found Loop0 service\n");
    check("stop scan", bt_le_scan_stop());
    check("create", bt_conn_le_create(addr, BT_CONN_LE_CREATE_CONN,
                                      BT_LE_CONN_PARAM_DEFAULT, &peer));
}

int main(void)
{
    int rc = bt_enable(NULL);
    if (rc) {
        check("enable", rc);
        return rc;
    }
    check("scan", bt_le_scan_start(BT_LE_SCAN_PASSIVE, scan));
    k_sem_take(&subscribed_ok, K_FOREVER);
    for (uint8_t seq = 1; seq <= ARRAY_SIZE(tests); seq++) {
        send_request(seq);
    }
    k_sem_take(&vitals, K_FOREVER);
    printk("PASS encrypted Loop0 exchange\n");
    return 0;
}
