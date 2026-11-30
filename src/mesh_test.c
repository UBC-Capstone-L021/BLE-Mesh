/* Portable protocol/state machine. All entry points run on one application thread. */
#include "mesh_test.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#if MT_NODE_COUNT < 2 || MT_NODE_COUNT > 3
#error "Use two or three nodes"
#endif
#if MT_ROWS >= 32
#error "Report mask overflow"
#endif
#if MT_MAX_MESSAGES > 65535
#error "The data counter is 16 bits"
#endif
#define MEMBERS ((1u << MT_NODE_COUNT) - 1u)
#define LOG(t, ...) do { if ((t)->ops.log) (t)->ops.log((t)->user, __VA_ARGS__); } while (0)

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)get16(p) | ((uint32_t)get16(p + 2) << 16);
}
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16));
}
static void increment(uint16_t *n) { if (*n != UINT16_MAX) ++*n; }
static bool rate_valid(uint8_t rate) { return rate == 1 || rate == 8 || rate == 10 || rate == 20 || rate == 50; }
static bool unicast(uint16_t addr) { return addr > 0 && addr < 0x8000; }
static bool group_valid(uint16_t addr) { return addr >= 0xc000 && addr <= 0xfeff; }
static bool coordinator(const struct mt_test *t) { return t->nodes[0] == t->self; }
static int slot(const struct mt_test *t, uint16_t addr)
{
    for (int i = 0; i < MT_NODE_COUNT; ++i) if (t->nodes[i] == addr) return i;
    return -1;
}
/* Slot 0 coordinates and receives. Slot 1 is the sole sender in single mode;
 * with three nodes it is the peer with the lower unicast address.
 */
static bool sender(const struct mt_test *t, int i) { return i == 1 || t->mode == MT_ALL; }
static uint32_t duration(const struct mt_test *t) { return t->count * (1000u / t->rate); }
static int send_value(struct mt_test *t, uint16_t dst, uint8_t op, uint32_t value)
{
    uint8_t data[8]; put32(data, t->run); put32(data + 4, value);
    return t->ops.send(t->user, &t->cfg, dst, op, data);
}
static int send_data(struct mt_test *t, uint16_t sequence)
{
    uint8_t data[MT_PAYLOAD_SIZE];
    /* The fake measurement is constant within a run. Its exact 32-bit pattern
     * doubles as the run marker, so delayed packets cannot enter a later run. */
    put32(data, t->run);
    data[4] = MT_TEST_BATTERY_PERCENT;
    data[5] = MT_TEST_FLAGS;
    put16(data + 6, sequence);
    return t->ops.send(t->user, &t->cfg, t->cfg.group, MT_DATA, data);
}
static void reset_run(struct mt_test *t)
{
    struct mt_ops ops = t->ops;
    void *user = t->user;
    uint16_t self = t->self;
    memset(t, 0, sizeof(*t));
    t->ops = ops; t->user = user; t->self = self;
}
void mt_init(struct mt_test *t, uint16_t self, const struct mt_ops *ops, void *user)
{
    memset(t, 0, sizeof(*t)); t->self = self; t->ops = *ops; t->user = user;
}
bool mt_busy(const struct mt_test *t)
{
    return t->phase != MT_IDLE && t->phase != MT_DONE && t->phase != MT_ABORTED;
}
static void abort_run(struct mt_test *t, const char *reason, uint64_t now)
{
    LOG(t, "ABORT run=%08x reason=%s; no valid loss result\n", (unsigned)t->run, reason);
    t->phase = MT_ABORTED; t->complete = false;
    if (coordinator(t)) { t->cancel_retries = 3; t->next_control = now; }
}
bool mt_start(struct mt_test *t, const struct mt_config *cfg, uint32_t run,
              enum mt_mode mode, uint8_t rate, uint64_t now)
{
    if (mt_busy(t) || !unicast(t->self) || !group_valid(cfg->group) ||
        !run || !rate_valid(rate) || (mode != MT_SINGLE && mode != MT_ALL)) return false;
    reset_run(t);
    t->cfg = *cfg; t->run = run; t->mode = (uint8_t)mode; t->rate = rate;
    t->count = rate * MT_DURATION_S;
    t->nodes[0] = t->self; t->phase = MT_DISCOVER;
    t->deadline = now + 3000; t->next_control = now;
    LOG(t, "PREPARE run=%08x mode=%s rate=%u count=%u group=0x%04x app_idx=0x%03x nodes=%u\n",
        (unsigned)run, mode == MT_SINGLE ? "single" : "all", rate, t->count,
        cfg->group, cfg->app_idx, MT_NODE_COUNT);
    return true;
}
static uint16_t longest_gap(const struct mt_test *t, int i)
{
    uint16_t longest = 0, current = 0;
    if (t->nodes[i] == t->self || !sender(t, i)) return 0;
    for (uint16_t seq = 0; seq < t->count; ++seq) {
        if (t->seen[i][seq / 8] & (1u << (seq % 8))) current = 0;
        else { ++current; if (current > longest) longest = current; }
    }
    return longest;
}
/* Local serial telemetry only: no additional mesh traffic during measurement.
 * A live expected-minus-received value would include unsent/in-flight packets,
 * so only final RX_RESULT rows classify messages as missing.
 */
static void print_progress(struct mt_test *t, uint64_t now)
{
    if ((t->phase != MT_RUNNING && t->phase != MT_DRAIN) ||
        now < t->next_progress || now >= t->end_at + 5000) return;
    /* Do not print catch-up bursts if the application thread was delayed. */
    t->next_progress = now + 1000;
    unsigned received = 0, expected = 0, duplicates = 0;
    for (int i = 0; i < MT_NODE_COUNT; ++i) {
        if (t->nodes[i] == t->self || !sender(t, i)) continue;
        received += t->unique[i]; expected += t->count;
        duplicates += t->duplicates[i];
    }
    LOG(t, "TEST_PROGRESS,run=%08x,node=0x%04x,phase=%s,elapsed_s=%u,attempted=%u,send_errors=%u,schedule_skips=%u,rx_queue_drops=%u,rx_unique=%u,rx_expected=%u,rx_duplicates=%u\n",
        (unsigned)t->run, t->self, t->phase == MT_RUNNING ? "RUN" : "DRAIN",
        (unsigned)((now - t->start_at) / 1000), t->attempted, t->send_errors,
        t->skipped, t->rx_queue_drops, received, expected, duplicates);
}
static void print_report(struct mt_test *t, int receiver)
{
    const uint16_t *r = t->reports[receiver];
    LOG(t, "TX_RESULT,run=%08x,node=0x%04x,mode=%s,rate=%u,planned=%u,attempted=%u,send_errors=%u,schedule_skips=%u,rx_queue_drops=%u\n",
        (unsigned)t->run, t->nodes[receiver], t->mode == MT_SINGLE ? "single" : "all",
        t->rate, sender(t, receiver) ? t->count : 0, r[0], r[1], r[2], r[3]);
    for (int src = 0; src < MT_NODE_COUNT; ++src) {
        if (src == receiver || !sender(t, src)) continue;
        uint16_t received = r[4 + src * 3];
        uint16_t missing = t->count - received;
        uint32_t loss = (uint32_t)missing * 10000u / t->count;
        char rssi[16] = "NA";
        if (r[MT_RSSI_SAMPLES_ROW(src)] && r[MT_RSSI_AVG_ROW(src)] != MT_RSSI_UNAVAILABLE) {
            int mean = (int)r[MT_RSSI_AVG_ROW(src)] - MT_RSSI_OFFSET;
            int magnitude = mean < 0 ? -mean : mean;
            snprintf(rssi, sizeof(rssi), "%s%d.%d", mean < 0 ? "-" : "",
                     magnitude / 10, magnitude % 10);
        }
        LOG(t, "RX_RESULT,run=%08x,src=0x%04x,dst=0x%04x,expected=%u,unique=%u,missing=%u,loss_pct=%u.%02u,duplicates=%u,longest_gap=%u,avg_rssi_dbm=%s,rssi_samples=%u\n",
            (unsigned)t->run, t->nodes[src], t->nodes[receiver], t->count, received,
            missing, (unsigned)(loss / 100), (unsigned)(loss % 100), r[5 + src * 3], r[6 + src * 3],
            rssi, r[MT_RSSI_SAMPLES_ROW(src)]);
    }
}
static void finish(struct mt_test *t, uint64_t now)
{
    int me = slot(t, t->self);
    uint16_t *r = t->reports[me];
    r[0] = t->attempted; r[1] = t->send_errors; r[2] = t->skipped; r[3] = t->rx_queue_drops;
    for (int i = 0; i < MT_NODE_COUNT; ++i) {
        r[4 + i * 3] = t->unique[i]; r[5 + i * 3] = t->duplicates[i];
        r[6 + i * 3] = longest_gap(t, i);
        r[MT_RSSI_SAMPLES_ROW(i)] = t->rssi_samples[i];
        r[MT_RSSI_AVG_ROW(i)] = t->rssi_samples[i] ?
            (uint16_t)(t->rssi_sum[i] * 10 / t->rssi_samples[i] + MT_RSSI_OFFSET) :
            MT_RSSI_UNAVAILABLE;
    }
    t->report_mask[me] = MT_ALL_ROWS; t->complete = true; t->phase = MT_DONE;
    print_report(t, me);
    if (coordinator(t)) {
        t->phase = MT_COLLECT; t->deadline = now + 20000; t->next_control = now;
    }
}
void mt_results(struct mt_test *t, uint64_t now)
{
    if (!t->complete) { LOG(t, "No completed result; phase=%u\n", t->phase); return; }
    for (int i = 0; i < MT_NODE_COUNT; ++i)
        if (t->report_mask[i] == MT_ALL_ROWS) print_report(t, i);
    if (coordinator(t)) {
        t->phase = MT_COLLECT; t->deadline = now + 20000; t->next_control = now;
    }
}
void mt_note_rx_drop(struct mt_test *t, uint32_t count)
{
    if (t->phase == MT_COUNTDOWN || t->phase == MT_RUNNING || t->phase == MT_DRAIN) {
        uint32_t total = t->rx_queue_drops + count;
        t->rx_queue_drops = total > UINT16_MAX ? UINT16_MAX : (uint16_t)total;
    }
}

void mt_receive(struct mt_test *t, const struct mt_config *local,
                const struct mt_packet *p, uint64_t now)
{
    uint32_t run = get32(p->data), value = get32(p->data + 4);
    if (!unicast(p->src) || p->src == t->self || !run) return;
    if (p->op == MT_PREPARE) {
        uint8_t rate = p->data[4], mode = p->data[5];
        uint16_t count = get16(p->data + 6);
        if (!group_valid(p->dst) || p->dst != local->group || p->app_idx != local->app_idx ||
            !rate_valid(rate) || mode > MT_ALL || count != rate * MT_DURATION_S || count > MT_MAX_MESSAGES) return;
        /* An old PREPARE must never restart or clear the retained result. */
        if (run == t->run && p->src == t->nodes[0]) {
            if (t->phase == MT_PREPARED && rate == t->rate && mode == t->mode &&
                p->app_idx == t->cfg.app_idx && p->dst == t->cfg.group)
                send_value(t, p->src, MT_READY, MT_NODE_COUNT | (MT_PROTOCOL_VERSION << 8));
            return;
        }
        if (mt_busy(t)) return;
        reset_run(t); t->cfg = *local; t->run = run; t->rate = rate;
        t->mode = mode; t->count = count; t->nodes[0] = p->src;
        t->phase = MT_PREPARED; t->deadline = now + 20000;
        LOG(t, "READY run=%08x coordinator=0x%04x\n", (unsigned)run, p->src);
        send_value(t, p->src, MT_READY, MT_NODE_COUNT | (MT_PROTOCOL_VERSION << 8));
        return;
    }
    if (run != t->run || p->app_idx != t->cfg.app_idx) return;
    if (p->op == MT_DATA) {
        value = get16(p->data + 6);
        int i = slot(t, p->src);
        if (p->data[4] != MT_TEST_BATTERY_PERCENT || p->data[5] != MT_TEST_FLAGS ||
            p->dst != t->cfg.group || i < 0 || !sender(t, i) || value >= t->count ||
            (t->phase != MT_COUNTDOWN && t->phase != MT_RUNNING && t->phase != MT_DRAIN) ||
            now > t->end_at + 5000) return;
        uint8_t bit = (uint8_t)(1u << (value % 8));
        uint8_t *entry = &t->seen[i][value / 8];
        if (*entry & bit) increment(&t->duplicates[i]);
        else {
            *entry |= bit; ++t->unique[i];
            /* Bluetooth RSSI range is -127..+20 dBm; 127 means unavailable.
             * Use the first accepted delivery of each sequence, not duplicates.
             */
            if (p->rssi >= -127 && p->rssi <= 20) {
                t->rssi_sum[i] += p->rssi;
                ++t->rssi_samples[i];
            }
        }
        return;
    }
    if (p->op == MT_CANCEL && p->src == t->nodes[0] &&
        (p->dst == t->cfg.group || p->dst == t->self) && mt_busy(t)) {
        abort_run(t, "coordinator cancelled", now); return;
    }
    if (p->dst != t->self) return;
    if (p->op == MT_READY && coordinator(t) && t->phase == MT_DISCOVER) {
        if (value != (MT_NODE_COUNT | (MT_PROTOCOL_VERSION << 8))) { abort_run(t, "firmware/node-count mismatch", now); return; }
        if (slot(t, p->src) >= 0) return;
        for (int i = 1; i < MT_NODE_COUNT; ++i) {
            if (!t->nodes[i]) { t->nodes[i] = p->src; return; }
        }
        abort_run(t, "too many participants in group", now); return;
    }
    if (p->op == MT_ARM && p->src == t->nodes[0]) {
        uint16_t nodes[3] = {p->src, get16(p->data + 4), get16(p->data + 6)};
        bool included = false;
        for (int i = 0; i < MT_NODE_COUNT; ++i) {
            if (!unicast(nodes[i])) return;
            if (nodes[i] == t->self) included = true;
            for (int j = 0; j < i; ++j) if (nodes[j] == nodes[i]) return;
        }
        if (!included || (MT_NODE_COUNT == 2 && nodes[2] != 0)) return;
        if (t->phase == MT_PREPARED) {
            memcpy(t->nodes, nodes, sizeof(t->nodes)); t->phase = MT_ARMED_WAIT;
        }
        if (t->phase == MT_ARMED_WAIT && memcmp(t->nodes, nodes, sizeof(t->nodes)) == 0)
            send_value(t, p->src, MT_ARMED, 0);
        return;
    }
    int peer = slot(t, p->src);
    if (p->op == MT_ARMED && coordinator(t) && t->phase == MT_ARMING && peer > 0) {
        t->armed_mask |= (uint8_t)(1u << peer); return;
    }
    if (p->op == MT_START && p->src == t->nodes[0]) {
        if (t->phase == MT_ARMED_WAIT && value >= 1000 && value <= 5000) {
            t->start_at = now + value; t->end_at = t->start_at + duration(t);
            t->phase = MT_COUNTDOWN;
            LOG(t, "COUNTDOWN run=%08x starts_in_ms=%u\n", (unsigned)run, (unsigned)value);
        }
        /* Duplicate START only acknowledges; it cannot move the deadline. */
        if (t->phase == MT_COUNTDOWN) send_value(t, p->src, MT_STARTED, 0);
        return;
    }
    if (p->op == MT_STARTED && coordinator(t) && t->phase == MT_COUNTDOWN && peer > 0) {
        t->started_mask |= (uint8_t)(1u << peer); return;
    }
    if (p->op == MT_GET_RESULT && p->src == t->nodes[0] && t->complete && value < MT_ROWS) {
        int me = slot(t, t->self);
        uint32_t response = value | ((uint32_t)t->reports[me][value] << 8) | (1u << 24);
        send_value(t, p->src, MT_RESULT, response); return;
    }
    if (p->op == MT_RESULT && coordinator(t) && t->complete && peer > 0 && p->data[7] == 1) {
        uint8_t row = p->data[4];
        uint16_t v = get16(p->data + 5);
        if (row >= MT_ROWS || (row < 3 && v > t->count) ||
            (row >= 4 && row < MT_RSSI_BASE && (row - 4) % 3 != 1 && v > t->count)) return;
        if (row >= MT_RSSI_BASE) {
            bool mean_row = (row - MT_RSSI_BASE) % 2 != 0;
            if ((!mean_row && v > t->count) ||
                (mean_row && v != MT_RSSI_UNAVAILABLE && v > MT_RSSI_OFFSET + 200)) return;
        }
        if (t->report_mask[peer] & (1u << row)) return;
        t->reports[peer][row] = v; t->report_mask[peer] |= 1u << row;
        if (t->report_mask[peer] == MT_ALL_ROWS) print_report(t, peer);
    }
}

void mt_tick(struct mt_test *t, uint64_t now)
{
    if (t->phase == MT_ABORTED && t->cancel_retries && now >= t->next_control) {
        send_value(t, t->cfg.group, MT_CANCEL, 0);
        for (int i = 1; i < MT_NODE_COUNT; ++i)
            if (t->nodes[i]) send_value(t, t->nodes[i], MT_CANCEL, 0);
        --t->cancel_retries; t->next_control = now + 300;
    }
    if (t->phase == MT_DISCOVER) {
        if (now >= t->deadline) {
            for (int i = 1; i < MT_NODE_COUNT; ++i)
                if (!t->nodes[i]) { abort_run(t, "missing READY; check power/group/key", now); return; }
            if (MT_NODE_COUNT == 3 && t->nodes[1] > t->nodes[MT_NODE_COUNT - 1]) {
                uint16_t tmp = t->nodes[1]; t->nodes[1] = t->nodes[MT_NODE_COUNT - 1];
                t->nodes[MT_NODE_COUNT - 1] = tmp;
            }
            t->phase = MT_ARMING; t->armed_mask = 1;
            t->deadline = now + 4000; t->next_control = now;
            for (int i = 0; i < MT_NODE_COUNT; ++i)
                LOG(t, "PARTICIPANT run=%08x slot=%u node=0x%04x role=%s\n",
                    (unsigned)t->run, i, t->nodes[i],
                    t->mode == MT_ALL ? "sender+receiver" : sender(t, i) ? "sender" : "receiver");
        } else if (now >= t->next_control) {
            uint32_t value = t->rate | ((uint32_t)t->mode << 8) | ((uint32_t)t->count << 16);
            send_value(t, t->cfg.group, MT_PREPARE, value); t->next_control = now + 500;
        }
    }
    if (t->phase == MT_PREPARED || t->phase == MT_ARMED_WAIT) {
        if (now >= t->deadline) abort_run(t, "setup timed out", now);
    }
    if (t->phase == MT_ARMING) {
        if (t->armed_mask == MEMBERS) {
            t->phase = MT_COUNTDOWN; t->started_mask = 1;
            t->start_at = now + 3000; t->end_at = t->start_at + duration(t);
            t->next_control = now;
            LOG(t, "COUNTDOWN run=%08x starts_in_ms=3000\n", (unsigned)t->run);
        } else if (now >= t->deadline) { abort_run(t, "missing ARMED", now); return; }
        else if (now >= t->next_control) {
            uint32_t value = t->nodes[1];
            if (MT_NODE_COUNT == 3) value |= (uint32_t)t->nodes[MT_NODE_COUNT - 1] << 16;
            for (int i = 1; i < MT_NODE_COUNT; ++i)
                if (!(t->armed_mask & (1u << i))) send_value(t, t->nodes[i], MT_ARM, value);
            t->next_control = now + 300;
        }
    }
    if (t->phase == MT_COUNTDOWN) {
        if (coordinator(t) && t->started_mask != MEMBERS) {
            if (now + 1000 >= t->start_at) { abort_run(t, "missing START acknowledgement", now); return; }
            if (now >= t->next_control) {
                for (int i = 1; i < MT_NODE_COUNT; ++i)
                    if (!(t->started_mask & (1u << i)))
                        send_value(t, t->nodes[i], MT_START, (uint32_t)(t->start_at - now));
                t->next_control = now + 300;
            }
        }
        if (now >= t->start_at) {
            t->phase = MT_RUNNING;
            t->next_progress = t->start_at + 1000;
            LOG(t, "RUN run=%08x mode=%s rate=%u count=%u role=%s\n", (unsigned)t->run,
                t->mode == MT_SINGLE ? "single" : "all", t->rate, t->count,
                t->mode == MT_ALL ? "sender+receiver" :
                sender(t, slot(t, t->self)) ? "sender" : "receiver");
        }
    }
    if (t->phase == MT_RUNNING) {
        int me = slot(t, t->self);
        if (now >= t->end_at) {
            if (sender(t, me)) t->skipped += t->count - t->next_seq;
            t->phase = MT_DRAIN;
            LOG(t, "DRAIN run=%08x wait_ms=5000\n", (unsigned)t->run);
        } else if (sender(t, me)) {
            uint32_t period = 1000u / t->rate;
            uint64_t first = t->start_at + (t->mode == MT_ALL ? me * period / MT_NODE_COUNT : 0);
            if (now >= first) {
                uint16_t due = (uint16_t)((now - first) / period);
                if (due < t->count && due >= t->next_seq) {
                    t->skipped += due - t->next_seq; ++t->attempted;
                    if (send_data(t, due)) ++t->send_errors;
                    t->next_seq = due + 1;
                }
            }
        }
    }
    print_progress(t, now);
    if (t->phase == MT_DRAIN && now >= t->end_at + 5000) finish(t, now);
    if (t->phase == MT_COLLECT) {
        bool all = true;
        for (int i = 0; i < MT_NODE_COUNT; ++i) all &= t->report_mask[i] == MT_ALL_ROWS;
        if (all || now >= t->deadline) {
            for (int i = 1; i < MT_NODE_COUNT; ++i)
                if (t->report_mask[i] != MT_ALL_ROWS)
                    LOG(t, "RESULT_UNAVAILABLE run=%08x node=0x%04x missing_rows=0x%08x; Button 2 retries\n",
                        (unsigned)t->run, t->nodes[i], (unsigned)(MT_ALL_ROWS & ~t->report_mask[i]));
            LOG(t, "FINISHED run=%08x reports=%s\n", (unsigned)t->run, all ? "complete" : "incomplete");
            t->phase = MT_DONE;
        } else if (now >= t->next_control) {
            for (int tries = 0; tries < (MT_NODE_COUNT - 1) * MT_ROWS; ++tries) {
                unsigned pos = t->request_cursor++ % ((MT_NODE_COUNT - 1) * MT_ROWS);
                int i = 1 + (int)(pos / MT_ROWS); unsigned row = pos % MT_ROWS;
                if (!(t->report_mask[i] & (1u << row))) {
                    send_value(t, t->nodes[i], MT_GET_RESULT, row); break;
                }
            }
            t->next_control = now + 150;
        }
    }
}
