#ifndef MESH_TEST_H
#define MESH_TEST_H

#include <stdbool.h>
#include <stdint.h>

/* Same build on every participant. Two or three nodes are supported. */
#ifndef MT_NODE_COUNT
#define MT_NODE_COUNT 2
#endif
#define MT_MAX_MESSAGES 3000
#define MT_DURATION_S 60
#define MT_PAYLOAD_SIZE 8
#define MT_PROTOCOL_VERSION 4
/* DATA: simulated int32 measurement/run marker, battery %, flags, uint16 counter.
 * Other messages retain the run ID + uint32 control value layout. */
#define MT_TEST_BATTERY_PERCENT 100
#define MT_TEST_FLAGS 0x03 /* bit 0 = valid, bit 1 = simulated */
/* Append RSSI fields to the original report rows: sample count and mean.
 * Mean is in tenths of dBm, biased by 1270; UINT16_MAX means unavailable.
 */
#define MT_RSSI_BASE (4 + 3 * MT_NODE_COUNT)
#define MT_RSSI_SAMPLES_ROW(src) (MT_RSSI_BASE + 2 * (src))
#define MT_RSSI_AVG_ROW(src) (MT_RSSI_SAMPLES_ROW(src) + 1)
#define MT_RSSI_OFFSET 1270
#define MT_RSSI_UNAVAILABLE UINT16_MAX
#define MT_ROWS (MT_RSSI_BASE + 2 * MT_NODE_COUNT)
#define MT_ALL_ROWS ((1u << MT_ROWS) - 1u)

enum mt_opcode {
    MT_DATA = 1, MT_PREPARE, MT_READY, MT_ARM, MT_ARMED,
    MT_START, MT_STARTED, MT_CANCEL, MT_GET_RESULT, MT_RESULT,
};
enum mt_phase {
    MT_IDLE, MT_DISCOVER, MT_PREPARED, MT_ARMING, MT_ARMED_WAIT,
    MT_COUNTDOWN, MT_RUNNING, MT_DRAIN, MT_COLLECT, MT_DONE, MT_ABORTED,
};
/* Single: coordinator (slot 0) receives; peer in slot 1 sends. */
enum mt_mode { MT_SINGLE = 0, MT_ALL = 1 };

struct mt_config { uint16_t group, app_idx; uint8_t ttl; };
struct mt_packet {
    uint16_t src, dst, app_idx;
    uint8_t op, data[MT_PAYLOAD_SIZE];
    int8_t rssi; /* Receive metadata only; never added to the DATA payload. */
};
struct mt_ops {
    int (*send)(void *user, const struct mt_config *cfg, uint16_t dst,
                uint8_t op, const uint8_t data[MT_PAYLOAD_SIZE]);
    void (*log)(void *user, const char *format, ...);
};
struct mt_test {
    struct mt_ops ops;
    void *user;
    uint16_t self;
    struct mt_config cfg;
    enum mt_phase phase;
    uint32_t run;
    uint16_t nodes[MT_NODE_COUNT], count, next_seq;
    uint8_t mode, rate, armed_mask, started_mask;
    uint64_t deadline, next_control, start_at, end_at;
    uint64_t next_progress;
    bool complete;
    uint16_t attempted, send_errors, skipped, rx_queue_drops;
    uint16_t unique[MT_NODE_COUNT], duplicates[MT_NODE_COUNT];
    int32_t rssi_sum[MT_NODE_COUNT];
    uint16_t rssi_samples[MT_NODE_COUNT];
    uint8_t seen[MT_NODE_COUNT][(MT_MAX_MESSAGES + 7) / 8];
    uint16_t reports[MT_NODE_COUNT][MT_ROWS];
    uint32_t report_mask[MT_NODE_COUNT];
    uint16_t request_cursor;
    uint8_t cancel_retries;
};

void mt_init(struct mt_test *t, uint16_t self, const struct mt_ops *ops, void *user);
bool mt_busy(const struct mt_test *t);
bool mt_start(struct mt_test *t, const struct mt_config *cfg, uint32_t run,
              enum mt_mode mode, uint8_t rate, uint64_t now);
void mt_receive(struct mt_test *t, const struct mt_config *local,
                const struct mt_packet *p, uint64_t now);
void mt_tick(struct mt_test *t, uint64_t now);
void mt_results(struct mt_test *t, uint64_t now);
void mt_note_rx_drop(struct mt_test *t, uint32_t count);

#endif
