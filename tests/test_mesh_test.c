/* Deterministic multi-node simulation of the exact firmware protocol core.
 * No Bluetooth mocks inside the core: this transport injects loss/delay/errors.
 */
#include "mesh_test.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MAX_NODES 4
#define MAX_EVENTS 4096
struct delivery { uint64_t at; int target; struct mt_packet packet; };
static struct mt_test nodes[MAX_NODES];
static struct mt_config configs[MAX_NODES];
static struct delivery heap[MAX_EVENTS];
static unsigned heap_size;
static uint64_t clock_ms;
static int active_nodes;
static int drop_opcode, drop_source, drop_target;
static int powered_off;
static bool data_loss, duplicate_data, reordered_data, send_failure, drop_first_control;
static unsigned control_seen[MAX_NODES][MAX_NODES][MT_RESULT + 1];
static unsigned unavailable_logs, abort_logs, report_logs;
static bool verbose;
static char rssi_log[MAX_NODES][MAX_NODES][MAX_NODES][64];
struct progress_log {
    unsigned run, lines, elapsed, attempted, errors, skips, drops;
    unsigned received, expected, duplicates;
    uint64_t logged_at;
    char phase[16];
};
static struct progress_log progress[MAX_NODES];

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void push(struct delivery d)
{
    assert(heap_size < MAX_EVENTS);
    unsigned i = heap_size++;
    while (i && heap[(i - 1) / 2].at > d.at) {
        heap[i] = heap[(i - 1) / 2]; i = (i - 1) / 2;
    }
    heap[i] = d;
}
static struct delivery pop(void)
{
    struct delivery out = heap[0], last = heap[--heap_size];
    unsigned i = 0;
    while (2 * i + 1 < heap_size) {
        unsigned child = 2 * i + 1;
        if (child + 1 < heap_size && heap[child + 1].at < heap[child].at) ++child;
        if (last.at <= heap[child].at) break;
        heap[i] = heap[child]; i = child;
    }
    heap[i] = last;
    return out;
}
static bool missing(uint32_t seq, uint16_t count)
{
    return seq % 10 == 0 || seq >= (uint32_t)(count - 3);
}
static int transmit(void *user, const struct mt_config *cfg, uint16_t dst,
                    uint8_t op, const uint8_t data[8])
{
    int src = (int)(intptr_t)user;
    uint32_t seq = (uint32_t)data[6] | ((uint32_t)data[7] << 8);
    if (op == MT_DATA) {
        assert(read32(data) == nodes[src].run);
        assert(data[4] == MT_TEST_BATTERY_PERCENT && data[5] == MT_TEST_FLAGS);
        assert(seq < nodes[src].count);
        if (nodes[src].rate == 8) {
            uint64_t slot_at = nodes[src].start_at + seq * 125u +
                (nodes[src].mode == MT_ALL ? src * 125u / MT_NODE_COUNT : 0);
            /* Eight-Hz slots are exactly 125 ms; simulation ticks every 5 ms. */
            assert(clock_ms >= slot_at && clock_ms < slot_at + 5);
        }
    }
    if (send_failure && src == 1 && op == MT_DATA && seq == 25) return -12;
    /* Test control/report packets must stay out of the local data window. */
    if (op != MT_DATA) assert(nodes[src].phase != MT_RUNNING && nodes[src].phase != MT_DRAIN);
    for (int dst_i = 0; dst_i < active_nodes; ++dst_i) {
        if (dst_i == powered_off || dst_i == src ||
            (dst != configs[dst_i].group && dst != nodes[dst_i].self)) continue;
        if (op == drop_opcode && (drop_source < 0 || src == drop_source) &&
            (drop_target < 0 || dst_i == drop_target)) continue;
        if (drop_first_control && op != MT_DATA && !control_seen[src][dst_i][op]++) continue;
        if (data_loss && src == 0 && dst_i == 1 && op == MT_DATA && missing(seq, nodes[0].count)) continue;
        struct delivery d = {
            .at = clock_ms + 3, .target = dst_i,
            .packet = {.src = nodes[src].self, .dst = dst, .app_idx = cfg->app_idx, .op = op,
                       .rssi = (int8_t)(-50 - 10 * src - 3 * dst_i - (int)(seq % 2))},
        };
        memcpy(d.packet.data, data, 8);
        if (reordered_data && op == MT_DATA && seq == 2) d.at += 250;
        push(d);
        if (duplicate_data && op == MT_DATA && seq % 37 == 0) {
            d.at += 7; d.packet.rssi = -10; push(d);
        }
    }
    return 0;
}
static void log_message(void *user, const char *fmt, ...)
{
    int logger = (int)(intptr_t)user;
    if (strstr(fmt, "TEST_PROGRESS")) {
        char line[384]; unsigned run, node;
        struct progress_log *p = &progress[logger];
        if (p->run != nodes[logger].run) {
            memset(p, 0, sizeof(*p)); p->run = nodes[logger].run;
        }
        va_list args; va_start(args, fmt);
        int length = vsnprintf(line, sizeof(line), fmt, args);
        va_end(args);
        assert(length > 0 && (unsigned)length < sizeof(line));
        assert(sscanf(line, "TEST_PROGRESS,run=%x,node=0x%x,phase=%15[^,],elapsed_s=%u,attempted=%u,send_errors=%u,schedule_skips=%u,rx_queue_drops=%u,rx_unique=%u,rx_expected=%u,rx_duplicates=%u",
                      &run, &node, p->phase, &p->elapsed, &p->attempted, &p->errors,
                      &p->skips, &p->drops, &p->received, &p->expected, &p->duplicates) == 11);
        assert(run == nodes[logger].run && node == nodes[logger].self);
        assert(nodes[logger].phase == MT_RUNNING || nodes[logger].phase == MT_DRAIN);
        assert(!strcmp(p->phase, nodes[logger].phase == MT_RUNNING ? "RUN" : "DRAIN"));
        assert(p->elapsed >= 1 && p->elapsed < MT_DURATION_S + 5);
        assert(!p->lines || clock_ms >= p->logged_at + 1000);
        assert(p->errors <= p->attempted && p->received <= p->expected);
        p->logged_at = clock_ms; ++p->lines;
    }
    if (strstr(fmt, "RESULT_UNAVAILABLE")) ++unavailable_logs;
    if (strstr(fmt, "ABORT")) ++abort_logs;
    if (strstr(fmt, "RX_RESULT")) {
        ++report_logs;
        char line[384]; unsigned run, src, dst;
        va_list args; va_start(args, fmt);
        int length = vsnprintf(line, sizeof(line), fmt, args);
        va_end(args);
        assert(length > 0 && (unsigned)length < sizeof(line));
        assert(sscanf(line, "RX_RESULT,run=%x,src=0x%x,dst=0x%x", &run, &src, &dst) == 3);
        assert(run == nodes[logger].run && src >= 1 && src <= MAX_NODES && dst >= 1 && dst <= MAX_NODES);
        const char *rssi = strstr(line, "avg_rssi_dbm=");
        assert(rssi && strlen(rssi) < sizeof(rssi_log[0][0][0]));
        strcpy(rssi_log[logger][dst - 1][src - 1], rssi);
    }
    if (verbose) { va_list args; va_start(args, fmt); vprintf(fmt, args); va_end(args); }
}
static const struct mt_ops ops = {.send = transmit, .log = log_message};
static void setup(void)
{
    memset(nodes, 0, sizeof(nodes)); memset(configs, 0, sizeof(configs));
    memset(control_seen, 0, sizeof(control_seen));
    memset(rssi_log, 0, sizeof(rssi_log));
    memset(progress, 0, sizeof(progress));
    heap_size = 0; clock_ms = 0; active_nodes = MT_NODE_COUNT;
    data_loss = duplicate_data = reordered_data = send_failure = drop_first_control = false;
    drop_opcode = 0; drop_source = drop_target = -1;
    powered_off = -1;
    unavailable_logs = abort_logs = report_logs = 0;
    for (int i = 0; i < MAX_NODES; ++i) {
        configs[i] = (struct mt_config){.group = 0xc000, .app_idx = 1, .ttl = 5};
        mt_init(&nodes[i], (uint16_t)(i + 1), &ops, (void *)(intptr_t)i);
    }
}
static void step(int stalled_node)
{
    for (int i = 0; i < active_nodes; ++i)
        if (i != stalled_node && i != powered_off) mt_tick(&nodes[i], clock_ms);
    while (heap_size && heap[0].at <= clock_ms) {
        struct delivery d = pop();
        if (d.target != powered_off) mt_receive(&nodes[d.target], &configs[d.target], &d.packet, clock_ms);
    }
    clock_ms += 5;
}
static void advance(uint64_t end)
{
    while (clock_ms < end) step(-1);
}
static void start(enum mt_mode mode, uint8_t rate)
{
    assert(mt_start(&nodes[0], &configs[0], 0x12345678, mode, rate, clock_ms));
}
static void verify_complete(enum mt_mode mode, uint8_t rate)
{
    for (int i = 0; i < active_nodes; ++i) {
        assert(nodes[i].complete);
        assert(nodes[i].phase == MT_DONE);
        assert(nodes[i].attempted == ((i == 1 || mode == MT_ALL) ? rate * MT_DURATION_S : 0));
        assert(nodes[i].send_errors == 0 && nodes[i].skipped == 0);
        assert(nodes[0].report_mask[i] == MT_ALL_ROWS);
        assert(progress[i].lines == 64 && progress[i].elapsed == 64);
        assert(!strcmp(progress[i].phase, "DRAIN"));
        assert(progress[i].attempted == nodes[i].attempted);
        assert(progress[i].errors == 0 && progress[i].skips == 0 && progress[i].drops == 0);
        unsigned expected_total = (mode == MT_ALL ? MT_NODE_COUNT - 1 : i != 1) * rate * MT_DURATION_S;
        assert(progress[i].received == expected_total && progress[i].expected == expected_total);
        for (int j = 0; j < active_nodes; ++j) {
            unsigned expected = i != j && (j == 1 || mode == MT_ALL) ? rate * MT_DURATION_S : 0;
            assert(nodes[i].unique[j] == expected);
            assert(nodes[0].reports[i][4 + 3 * j] == expected);
            assert(nodes[i].rssi_samples[j] == expected);
            assert(nodes[0].reports[i][MT_RSSI_SAMPLES_ROW(j)] == expected);
            unsigned mean = expected ? MT_RSSI_OFFSET + (-50 - 10 * j - 3 * i) * 10 - 5 : MT_RSSI_UNAVAILABLE;
            assert(nodes[0].reports[i][MT_RSSI_AVG_ROW(j)] == mean);
            if (expected) assert(!strcmp(rssi_log[0][i][j], rssi_log[i][i][j]));
        }
    }
}

int main(int argc, char **argv)
{
    (void)argv; verbose = argc > 1;
    const uint8_t rates[] = {1, 8, 10, 20, 50};
    for (unsigned r = 0; r < sizeof(rates); ++r) {
        for (int mode = MT_SINGLE; mode <= MT_ALL; ++mode) {
            setup(); start((enum mt_mode)mode, rates[r]); advance(95000);
            verify_complete((enum mt_mode)mode, rates[r]);
        }
    }
    puts("PASS: single/all senders at 1/8/10/20/50 Hz, complete per-direction reports and 125-ms pacing");

    setup();
    int receiver = MT_NODE_COUNT - 1;
    assert(mt_start(&nodes[receiver], &configs[receiver], 0x12345678, MT_SINGLE, 8, clock_ms));
    advance(95000);
    for (int i = 0; i < active_nodes; ++i) {
        assert(nodes[i].complete && nodes[i].phase == MT_DONE);
        assert(nodes[i].nodes[0] == nodes[receiver].self && nodes[i].nodes[1] == nodes[0].self);
        assert(nodes[i].attempted == (i == 0 ? 480 : 0));
        assert(nodes[i].unique[1] == (i == 0 ? 0 : 480));
        assert(nodes[receiver].report_mask[i] == MT_ALL_ROWS);
    }
    assert(progress[receiver].attempted == 0 && progress[receiver].received == 480);
    puts("PASS: highest-address board can initiate as receiver; lowest-address peer sends");

    setup(); start(MT_SINGLE, 1);
    while (nodes[0].unique[1] < 10 && clock_ms < 20000) step(-1);
    assert(nodes[0].unique[1] == 10);
    powered_off = 1;
    advance(95000);
    assert(nodes[0].complete && nodes[0].phase == MT_DONE);
    assert(nodes[0].attempted == 0 && nodes[0].unique[1] == 10);
    assert(nodes[0].count - nodes[0].unique[1] == 50);
    assert(nodes[0].reports[0][7] == 10 && nodes[0].reports[0][9] == 50);
    assert(nodes[0].report_mask[0] == MT_ALL_ROWS && nodes[0].report_mask[1] != MT_ALL_ROWS);
    assert(nodes[0].rssi_samples[1] == 10 && unavailable_logs == 1 && abort_logs == 0);
    assert(progress[0].received == 10 && progress[0].expected == 60 && progress[0].attempted == 0);
    assert(!strcmp(rssi_log[0][0][1], "avg_rssi_dbm=-60.5,rssi_samples=10\n"));
    puts("PASS: receiver finishes with 50 missing messages and RSSI after sender powers off");

    setup(); start(MT_SINGLE, 10);
    while (nodes[1].phase != MT_COUNTDOWN) step(-1);
    struct mt_packet sample = {
        .src = 2, .dst = 0xc000, .app_idx = 1, .op = MT_DATA, .rssi = -60,
        .data = {0x78, 0x56, 0x34, 0x12, MT_TEST_BATTERY_PERCENT, MT_TEST_FLAGS, 0, 0},
    };
    sample.data[0] ^= 1; /* Valid shape, wrong run: must not contaminate this run. */
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    assert(nodes[0].unique[1] == 0);
    sample.data[0] ^= 1; sample.data[4] = 101;
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    assert(nodes[0].unique[1] == 0);
    sample.data[4] = MT_TEST_BATTERY_PERCENT; sample.data[5] = 0;
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    assert(nodes[0].unique[1] == 0);
    sample.data[5] = MT_TEST_FLAGS; sample.data[6] = 0xff; sample.data[7] = 0xff;
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    assert(nodes[0].unique[1] == 0);
    sample.data[6] = 0; sample.data[7] = 0;
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    assert(nodes[0].unique[1] == 1);
    advance(95000); verify_complete(MT_SINGLE, 10);
    puts("PASS: eight-byte measurement/battery/flags/counter layout and stale/malformed data rejection");

    setup(); start(MT_SINGLE, 10);
    struct mt_packet old_ready = {
        .src = 2, .dst = 1, .app_idx = 1, .op = MT_READY,
        .data = {0x78, 0x56, 0x34, 0x12, MT_NODE_COUNT, 3, 0, 0},
    };
    mt_receive(&nodes[0], &configs[0], &old_ready, clock_ms);
    assert(nodes[0].phase == MT_ABORTED && nodes[0].attempted == 0);
    puts("PASS: old protocol version rejected before measurement");

    setup(); data_loss = duplicate_data = reordered_data = true;
    start(MT_ALL, 10); advance(95000);
    unsigned expected = 0;
    for (uint32_t s = 0; s < 600; ++s) if (!missing(s, 600)) ++expected;
    assert(nodes[1].unique[0] == expected && expected == 537);
    assert(nodes[1].duplicates[0] > 0);
    assert(nodes[0].reports[1][6] == 3); /* trailing missing streak */
    assert(nodes[0].reports[1][4] == expected);
    assert(nodes[0].unique[1] == 600);
    unsigned total_received = 0, total_duplicates = 0;
    for (int src = 0; src < active_nodes; ++src) {
        total_received += nodes[1].unique[src]; total_duplicates += nodes[1].duplicates[src];
    }
    assert(progress[1].received == total_received && progress[1].duplicates == total_duplicates);
    int32_t expected_rssi_sum = 0;
    for (unsigned seq = 0; seq < 600; ++seq) {
        if (!missing(seq, 600)) expected_rssi_sum += -53 - (int)(seq % 2);
    }
    assert(nodes[1].rssi_sum[0] == expected_rssi_sum && nodes[1].rssi_samples[0] == 537);
    assert(nodes[0].reports[1][MT_RSSI_AVG_ROW(0)] == MT_RSSI_OFFSET + expected_rssi_sum * 10 / 537);
    puts("PASS: first/last losses, duplicate suppression, reordered arrival, longest gap");

    const int setup_drops[] = {MT_READY, MT_ARM, MT_ARMED, MT_START, MT_STARTED};
    for (unsigned k = 0; k < sizeof(setup_drops) / sizeof(setup_drops[0]); ++k) {
        setup(); drop_opcode = setup_drops[k]; start(MT_ALL, 10); advance(30000);
        assert(nodes[0].phase == MT_ABORTED && !nodes[0].complete);
        for (int i = 0; i < active_nodes; ++i) {
            assert(nodes[i].attempted == 0 && progress[i].lines == 0);
        }
    }
    puts("PASS: missing readiness/arm/start acknowledgements abort before measurement");

    setup(); drop_first_control = true; start(MT_ALL, 10); advance(95000);
    verify_complete(MT_ALL, 10);
    puts("PASS: transient control and result loss recovered by bounded retries");

    setup(); drop_opcode = MT_RESULT; drop_source = MT_NODE_COUNT - 1;
    start(MT_SINGLE, 10); advance(95000);
    assert(nodes[0].complete && nodes[0].report_mask[MT_NODE_COUNT - 1] != MT_ALL_ROWS);
    assert(unavailable_logs == 1);
    drop_opcode = 0; mt_results(&nodes[0], clock_ms); advance(clock_ms + 20000);
    assert(nodes[0].report_mask[MT_NODE_COUNT - 1] == MT_ALL_ROWS);
    puts("PASS: unavailable summary is not zero delivery; later retrieval succeeds");

    const uint8_t error_rates[] = {8, 10};
    for (unsigned r = 0; r < sizeof(error_rates); ++r) {
        setup(); send_failure = true; start(MT_SINGLE, error_rates[r]); advance(95000);
        assert(nodes[1].attempted == error_rates[r] * MT_DURATION_S && nodes[1].send_errors == 1);
        assert(nodes[0].unique[1] == nodes[0].count - 1 && nodes[0].reports[1][1] == 1);
        assert(progress[1].errors == 1 && progress[1].attempted == nodes[0].count);
        assert(progress[0].received == nodes[0].count - 1);
    }
    puts("PASS: local submission errors reported separately");

    for (unsigned r = 0; r < sizeof(error_rates); ++r) {
        setup(); start(MT_SINGLE, error_rates[r]);
        while (!nodes[1].start_at) step(-1);
        uint64_t stall_at = nodes[1].start_at + 1000;
        while (clock_ms < 95000) step(clock_ms >= stall_at && clock_ms < stall_at + 500 ? 1 : -1);
        assert(nodes[1].skipped == error_rates[r] / 2);
        assert(nodes[1].attempted == nodes[1].count - nodes[1].skipped);
        assert(nodes[0].unique[1] == nodes[1].attempted);
        assert(progress[1].skips == error_rates[r] / 2);
    }
    puts("PASS: delayed scheduler skips slots without catch-up bursts");

    setup(); start(MT_ALL, 10); advance(1000);
    assert(!mt_start(&nodes[0], &configs[0], 17, MT_SINGLE, 20, clock_ms));
    advance(95000);
    uint16_t before = nodes[1].unique[0];
    struct mt_packet p = {.src = nodes[0].self, .dst = 0xc000, .app_idx = 1, .op = MT_PREPARE,
                          .data = {0x78,0x56,0x34,0x12,10,MT_ALL,0x58,2}};
    mt_receive(&nodes[1], &configs[1], &p, clock_ms);
    assert(nodes[1].phase == MT_DONE && nodes[1].unique[0] == before);
    p.op = MT_DATA; memset(p.data + 4, 0, 4);
    p.data[4] = MT_TEST_BATTERY_PERCENT; p.data[5] = MT_TEST_FLAGS;
    mt_receive(&nodes[1], &configs[1], &p, clock_ms);
    assert(nodes[1].unique[0] == before);
    puts("PASS: busy starts and delayed old control/data cannot erase a completed result");

    setup(); active_nodes = MT_NODE_COUNT + 1; start(MT_SINGLE, 10); advance(30000);
    assert(nodes[0].phase == MT_ABORTED && nodes[0].attempted == 0);
    puts("PASS: extra responding participant rejected");

    setup(); configs[MT_NODE_COUNT - 1].app_idx = 2; start(MT_SINGLE, 10); advance(30000);
    assert(nodes[0].phase == MT_ABORTED && nodes[0].attempted == 0);
    puts("PASS: mismatched AppKey cannot silently join a valid run");

    setup(); start(MT_SINGLE, 10);
    while (nodes[0].phase != MT_RUNNING) step(-1);
    mt_note_rx_drop(&nodes[0], 5); advance(95000);
    assert(nodes[0].reports[0][3] == 5);
    assert(progress[0].drops == 5);
    puts("PASS: receiver event-queue loss retained in summary");

    setup(); drop_opcode = MT_DATA; drop_target = 0; start(MT_SINGLE, 10); advance(95000);
    assert(nodes[0].reports[0][7] == 0 && nodes[0].reports[0][9] == 600);
    assert(nodes[0].report_mask[1] == MT_ALL_ROWS);
    assert(progress[0].received == 0 && progress[0].expected == 600);
    assert(nodes[0].reports[0][MT_RSSI_AVG_ROW(1)] == MT_RSSI_UNAVAILABLE);
    assert(!strcmp(rssi_log[0][0][1], "avg_rssi_dbm=NA,rssi_samples=0\n"));
    puts("PASS: genuinely zero reception is distinct from an unavailable report");

    setup(); drop_opcode = MT_DATA; drop_target = 0; start(MT_SINGLE, 10);
    while (nodes[1].phase != MT_COUNTDOWN) step(-1);
    sample.data[6] = 0; sample.rssi = -60;
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    sample.rssi = -10; /* A stronger duplicate must not bias the average. */
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    sample.data[6] = 1; sample.rssi = -71;
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    sample.data[6] = 2; sample.rssi = 127; /* Unavailable RSSI, valid DATA. */
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    sample.rssi = -20; /* Still a duplicate, not a new sample. */
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    sample.data[6] = 3; sample.rssi = -128;
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    advance(95000);
    assert(nodes[0].unique[1] == 4 && nodes[0].rssi_samples[1] == 2);
    assert(nodes[0].reports[0][MT_RSSI_AVG_ROW(1)] == MT_RSSI_OFFSET - 655);
    assert(!strcmp(rssi_log[0][0][1], "avg_rssi_dbm=-65.5,rssi_samples=2\n"));
    assert(nodes[0].reports[0][MT_RSSI_SAMPLES_ROW(1)] == 2);
    mt_results(&nodes[0], clock_ms); advance(clock_ms + 1000);
    assert(!strcmp(rssi_log[0][0][1], "avg_rssi_dbm=-65.5,rssi_samples=2\n"));
    assert(mt_start(&nodes[0], &configs[0], 0x87654321, MT_SINGLE, 10, clock_ms));
    advance(clock_ms + 95000); /* A fresh run with no reception must reset RSSI. */
    assert(nodes[0].rssi_sum[1] == 0 && nodes[0].rssi_samples[1] == 0);
    assert(!strcmp(rssi_log[0][0][1], "avg_rssi_dbm=NA,rssi_samples=0\n"));
    puts("PASS: RSSI averages exclude duplicates/unavailable samples, survive collection/reprint, and reset per run");

    setup(); drop_opcode = MT_DATA; drop_target = 0; start(MT_SINGLE, 10);
    while (nodes[1].phase != MT_COUNTDOWN) step(-1);
    sample.data[6] = 0; sample.rssi = 127;
    mt_receive(&nodes[0], &configs[0], &sample, clock_ms);
    advance(95000);
    assert(nodes[0].unique[1] == 1);
    assert(!strcmp(rssi_log[0][0][1], "avg_rssi_dbm=NA,rssi_samples=0\n"));
    puts("PASS: received DATA with unavailable RSSI reports NA, not zero dBm");

    setup(); start(MT_ALL, 10);
    while (nodes[1].phase != MT_COUNTDOWN) step(-1);
    uint64_t original_start = nodes[1].start_at;
    struct mt_packet duplicate_start = {
        .src = nodes[0].self, .dst = nodes[1].self, .app_idx = 1, .op = MT_START,
        .data = {0x78,0x56,0x34,0x12,0xe8,3,0,0},
    };
    mt_receive(&nodes[1], &configs[1], &duplicate_start, clock_ms);
    assert(nodes[1].start_at == original_start);
    advance(95000); verify_complete(MT_ALL, 10);
    puts("PASS: duplicate START cannot move an already scheduled start");
    setup(); start(MT_SINGLE, 8);
    while (!nodes[1].start_at) step(-1);
    uint64_t pause_at = nodes[1].start_at + 1500;
    while (clock_ms < 95000) step(clock_ms >= pause_at && clock_ms < pause_at + 3500 ? 1 : -1);
    assert(progress[1].lines == 61 && progress[1].skips == 28);
    assert(progress[1].attempted == 452 && progress[0].received == 452);
    unsigned lines_before = progress[0].lines;
    mt_results(&nodes[0], clock_ms); advance(clock_ms + 5000);
    assert(progress[0].lines == lines_before);
    puts("PASS: live counters cover errors/loss/drops, stop after the run, and avoid catch-up log bursts");
    printf("All protocol simulations passed (%d-node build).\n", MT_NODE_COUNT);
    return 0;
}
