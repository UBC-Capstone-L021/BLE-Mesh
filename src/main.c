/* Button-controlled Bluetooth Mesh delivery tests for the nRF54L15 DK. */
#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/mesh.h>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <bluetooth/mesh/dk_prov.h>
#include <dk_buttons_and_leds.h>
#include "mesh_test.h"

/* Nordic's Company ID is for this local prototype only. */
#define COMPANY_ID 0x0059
#define DATA_MODEL_ID 0x1234
#define VENDOR_OP(op) BT_MESH_MODEL_OP_3(op, COMPANY_ID)
BUILD_ASSERT(BT_MESH_MODEL_BUF_LEN(VENDOR_OP(MT_DATA), MT_PAYLOAD_SIZE) <=
             BT_MESH_APP_UNSEG_SDU_MAX, "Test messages must be unsegmented");

struct app_event {
    bool button;
    uint32_t pressed;
    struct mt_packet packet;
};
K_MSGQ_DEFINE(events, sizeof(struct app_event), 64, 4);
/* Keep test setup/result/button events separate from offered data traffic. */
K_MSGQ_DEFINE(controls, sizeof(struct app_event), 16, 4);
static atomic_t ready;
static atomic_t rx_drops;
static atomic_t control_drops;
static struct mt_test test;
static uint8_t selected_rate = 1;
static struct k_thread test_thread;
K_THREAD_STACK_DEFINE(test_stack, 4096);

static int receive(uint8_t op, struct bt_mesh_msg_ctx *ctx, struct net_buf_simple *buf)
{
    if (!atomic_get(&ready)) return 0;
    struct app_event event = {
        .packet = { .src = ctx->addr, .dst = ctx->recv_dst,
                    .app_idx = ctx->app_idx, .op = op, .rssi = ctx->recv_rssi },
    };
    memcpy(event.packet.data, buf->data, MT_PAYLOAD_SIZE);
    bool control = op != MT_DATA;
    if (k_msgq_put(control ? &controls : &events, &event, K_NO_WAIT)) {
        if (op == MT_DATA) atomic_inc(&rx_drops);
        else atomic_inc(&control_drops);
    }
    return 0;
}

#define RX_HANDLER(name, op) \
    static int name(const struct bt_mesh_model *model, struct bt_mesh_msg_ctx *ctx, \
                    struct net_buf_simple *buf) \
    { (void)model; return receive(op, ctx, buf); }
RX_HANDLER(rx_data, MT_DATA)
RX_HANDLER(rx_prepare, MT_PREPARE)
RX_HANDLER(rx_ready, MT_READY)
RX_HANDLER(rx_arm, MT_ARM)
RX_HANDLER(rx_armed, MT_ARMED)
RX_HANDLER(rx_start, MT_START)
RX_HANDLER(rx_started, MT_STARTED)
RX_HANDLER(rx_cancel, MT_CANCEL)
RX_HANDLER(rx_get_result, MT_GET_RESULT)
RX_HANDLER(rx_result, MT_RESULT)

#define OP_ENTRY(op, handler) { VENDOR_OP(op), BT_MESH_LEN_EXACT(MT_PAYLOAD_SIZE), handler }
static const struct bt_mesh_model_op data_ops[] = {
    OP_ENTRY(MT_DATA, rx_data), OP_ENTRY(MT_PREPARE, rx_prepare),
    OP_ENTRY(MT_READY, rx_ready), OP_ENTRY(MT_ARM, rx_arm), OP_ENTRY(MT_ARMED, rx_armed),
    OP_ENTRY(MT_START, rx_start), OP_ENTRY(MT_STARTED, rx_started),
    OP_ENTRY(MT_CANCEL, rx_cancel), OP_ENTRY(MT_GET_RESULT, rx_get_result),
    OP_ENTRY(MT_RESULT, rx_result), BT_MESH_MODEL_OP_END,
};

/* Publication stores group/key/TTL. Only the test thread paces data packets. */
static int publication_update(const struct bt_mesh_model *model)
{
    (void)model;
    return -EAGAIN;
}
BT_MESH_MODEL_PUB_DEFINE(data_pub, publication_update,
                         BT_MESH_MODEL_BUF_LEN(VENDOR_OP(MT_DATA), MT_PAYLOAD_SIZE));
static void attention_on(const struct bt_mesh_model *model)
{
    (void)model; dk_set_leds(DK_ALL_LEDS_MSK);
}
static void attention_off(const struct bt_mesh_model *model)
{
    (void)model; dk_set_leds(DK_NO_LEDS_MSK);
}
static const struct bt_mesh_health_srv_cb health_callbacks = {
    .attn_on = attention_on, .attn_off = attention_off,
};
static struct bt_mesh_health_srv health_srv = { .cb = &health_callbacks };
BT_MESH_HEALTH_PUB_DEFINE(health_pub, 0);
static const struct bt_mesh_model root_models[] = {
    BT_MESH_MODEL_CFG_SRV, BT_MESH_MODEL_HEALTH_SRV(&health_srv, &health_pub),
};
static const struct bt_mesh_model vendor_models[] = {
    BT_MESH_MODEL_VND(COMPANY_ID, DATA_MODEL_ID, data_ops, &data_pub, NULL),
};
static struct bt_mesh_elem elements[] = { BT_MESH_ELEM(0, root_models, vendor_models) };
static const struct bt_mesh_comp composition = {
    .cid = COMPANY_ID, .elem = elements, .elem_count = ARRAY_SIZE(elements),
};

static struct mt_config configuration(void)
{
    struct mt_config cfg = {
        .group = data_pub.addr, .app_idx = data_pub.key, .ttl = data_pub.ttl,
    };
    bool bound = false;
    const struct bt_mesh_model *model = &vendor_models[0];
    for (unsigned i = 0; i < model->keys_cnt; ++i) bound |= model->keys[i] == data_pub.key;
    if (!bound || data_pub.period || data_pub.retransmit || data_pub.cred || data_pub.send_rel)
        cfg.group = BT_MESH_ADDR_UNASSIGNED;
    return cfg;
}

static int send_packet(void *user, const struct mt_config *cfg, uint16_t dst,
                       uint8_t op, const uint8_t data[MT_PAYLOAD_SIZE])
{
    (void)user;
    struct bt_mesh_msg_ctx ctx = {
        .app_idx = cfg->app_idx, .addr = dst, .send_ttl = cfg->ttl,
        .send_rel = false, .rnd_delay = false,
    };
    BT_MESH_MODEL_BUF_DEFINE(msg, VENDOR_OP(MT_DATA), MT_PAYLOAD_SIZE);
    bt_mesh_model_msg_init(&msg, VENDOR_OP(op));
    net_buf_simple_add_mem(&msg, data, MT_PAYLOAD_SIZE);
    /* Access resolves the subnet from the AppKey. Network retransmissions stay
     * enabled. No application data ACK/retry or publication retransmission.
     * Count submission failures; successful submission is not delivery.
     */
    return bt_mesh_model_send(&vendor_models[0], &ctx, &msg, NULL, NULL);
}
static void test_log(void *user, const char *format, ...)
{
    (void)user;
    va_list args; va_start(args, format); vprintk(format, args); va_end(args);
}
static const struct mt_ops test_ops = { .send = send_packet, .log = test_log };

static void handle_button(uint32_t pressed, uint64_t now)
{
    if (pressed & DK_BTN3_MSK) { mt_results(&test, now); return; }
    if (mt_busy(&test)) { printk("Test busy; wait for FINISHED.\n"); return; }
    if (pressed & DK_BTN4_MSK) {
        static const uint8_t rates[] = {1, 8, 10, 20, 50};
        for (unsigned i = 0; i < ARRAY_SIZE(rates); ++i) {
            if (selected_rate == rates[i]) {
                selected_rate = rates[(i + 1) % ARRAY_SIZE(rates)]; break;
            }
        }
        printk("Selected rate=%u messages/s per sender, duration=%us.\n", selected_rate, MT_DURATION_S);
        return;
    }
    if (!(pressed & (DK_BTN1_MSK | DK_BTN2_MSK))) return;
    struct mt_config cfg = configuration();
    uint32_t run;
    do { run = sys_rand32_get(); } while (!run || run == test.run);
    if (!mt_start(&test, &cfg, run, (pressed & DK_BTN2_MSK) ? MT_ALL : MT_SINGLE,
                  selected_rate, now)) {
        printk("Configure vendor 0059:1234 on ALL boards: shared bound AppKey, group publication/subscription, "
               "period=0, publication retransmit=0, friendship credentials off.\n");
    }
}

static void test_loop(void *p1, void *p2, void *p3)
{
    (void)p1; (void)p2; (void)p3;
    mt_init(&test, elements[0].rt->addr, &test_ops, NULL);
    for (;;) {
        struct app_event event;
        int err = k_msgq_get(&controls, &event, K_NO_WAIT);
        if (err) err = k_msgq_get(&events, &event, K_MSEC(5));
        uint64_t now = (uint64_t)k_uptime_get();
        if (!bt_mesh_is_provisioned()) {
            if (test.run) printk("Mesh reset: discarding current test/result.\n");
            mt_init(&test, 0, &test_ops, NULL);
            atomic_clear(&rx_drops);
            if (!err && event.button) printk("Provision this board using nRF Mesh first.\n");
            continue;
        }
        test.self = elements[0].rt->addr;
        mt_note_rx_drop(&test, (uint32_t)atomic_set(&rx_drops, 0));
        if (!err) {
            if (event.button) handle_button(event.pressed, now);
            else {
                struct mt_config cfg = configuration();
                mt_receive(&test, &cfg, &event.packet, now);
            }
        }
        mt_tick(&test, now);
        if (!mt_busy(&test)) {
            unsigned dropped = (unsigned)atomic_set(&control_drops, 0);
            if (dropped) printk("CONTROL_QUEUE_DROPS,count=%u\n", dropped);
        }
    }
}
static void buttons_changed(uint32_t state, uint32_t changed)
{
    uint32_t pressed = state & changed;
    if (!atomic_get(&ready) || !pressed) return;
    struct app_event event = { .button = true, .pressed = pressed };
    if (k_msgq_put(&controls, &event, K_NO_WAIT)) printk("Button event queue full; retry.\n");
}

int main(void)
{
    int err;
    printk("Starting Mesh Range Test v%u: vendor 0059:1234, %u participants.\n",
           MT_PROTOCOL_VERSION, MT_NODE_COUNT);
    err = dk_leds_init();
    if (err) { printk("LED init failed (%d)\n", err); return err; }
    err = dk_buttons_init(buttons_changed);
    if (err) { printk("Button init failed (%d)\n", err); return err; }
    err = bt_enable(NULL);
    if (err) { printk("Bluetooth init failed (%d)\n", err); return err; }
    err = bt_mesh_init(bt_mesh_dk_prov_init(), &composition);
    if (err) { printk("Mesh init failed (%d)\n", err); return err; }
    err = settings_load();
    if (err) { printk("Settings load failed (%d)\n", err); return err; }
    if (!bt_mesh_is_provisioned()) {
        err = bt_mesh_prov_enable(BT_MESH_PROV_ADV | BT_MESH_PROV_GATT);
        if (err) { printk("Provisioning enable failed (%d)\n", err); return err; }
        printk("Unprovisioned: add Mesh Data in nRF Mesh.\n");
    } else {
        printk("Restored node address 0x%04x, publication group 0x%04x, AppKey index 0x%03x.\n",
               elements[0].rt->addr, data_pub.addr, data_pub.key);
    }
    k_thread_create(&test_thread, test_stack, K_THREAD_STACK_SIZEOF(test_stack),
                    test_loop, NULL, NULL, NULL, 7, 0, K_NO_WAIT);
    k_thread_name_set(&test_thread, "mesh_test");
    atomic_set(&ready, 1);
    printk("DK labels: Button 0=receive (peer sends), Button 1=all senders, Button 2=results/retry, "
           "Button 3=rate (1Hz default; cycles 8/10/20/50/1).\n");
    printk("Test DATA: 8 bytes = simulated measurement(4), battery(1), flags(1), counter(2). "
           "No application DATA acknowledgements/retries.\n");
    printk("TEST_PROGRESS prints local error counters and receive progress once per second during RUN/DRAIN.\n");
    return 0;
}
