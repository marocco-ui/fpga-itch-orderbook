/*
 * ITCH 5.0 parser + order book on an ESP32-C3, timed in CPU cycles.
 *
 * The PC (tools/stream.py) sends length-prefixed ITCH messages over the
 * USB serial port. For each book message the firmware times decode +
 * book update with the CPU cycle counter (160 MHz, 6.25 ns per cycle)
 * and keeps a per-type histogram. Transport time is not included.
 *
 * When the tracked stock's book changes, the quoting layer (quote.c)
 * recomputes our bid and ask. Messages that change the quote are also
 * timed from the start of decode to the new quote ("tick to quote") and
 * reported as STAT Q.
 *
 * Control frames (2-byte big-endian length field):
 *   0xFFFF + locate(2)  START: reset book and stats, track this locate
 *   0x0000              END:   print the report, then wait for START
 *
 * Talks over the C3's built-in USB Serial/JTAG by default. For a board
 * whose USB goes through a USB-UART bridge chip (CP210x, CH340), build
 * with -DITCH_USE_UART0=1 instead.
 *
 * All output goes through out(), which writes with the serial driver
 * directly. printf() is not used after startup: once the driver owns
 * the port, ESP-IDF's simple console writes can collide with it and
 * get lost.
 */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef ITCH_USE_UART0
#define ITCH_USE_UART0 0
#endif

#if ITCH_USE_UART0
#include "driver/uart.h"
#else
#include "driver/usb_serial_jtag.h"
#endif
#include "esp_cpu.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "book.h"
#include "itch.h"
#include "quote.h"

#define RX_BUF      4096
#define MAX_MSG     64
#define HIST_BIN    8          /* cycles per histogram bin */
#define HIST_BINS   256        /* covers 0..2047 cycles; slower goes in max */
#define N_TYPES     7

static const char TYPES[N_TYPES] = { 'A', 'F', 'E', 'C', 'X', 'D', 'U' };

typedef struct {
    uint32_t count, min, max, over;
    uint64_t sum;
    uint32_t hist[HIST_BINS];
} stat_t;

static book_t   book;
static quote_t  quote;
static stat_t   stats[N_TYPES];
static stat_t   qstat;                 /* tick to quote */
static uint32_t qcheck, n_quotes;
static uint32_t n_msgs, n_other, n_errors, peak_orders, check, n_updates;
static uint32_t timer_overhead;

/* ------------------------------------------------------------ serial io */

static void io_init(void) {
#if ITCH_USE_UART0
    /* Pins and baud are already set up by the console; add RX/TX buffers. */
    uart_driver_install(UART_NUM_0, RX_BUF, RX_BUF, 0, NULL, 0);
#else
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = RX_BUF;
    cfg.tx_buffer_size = RX_BUF;
    usb_serial_jtag_driver_install(&cfg);
#endif
}

static int io_read(uint8_t *buf, int n) {
#if ITCH_USE_UART0
    return uart_read_bytes(UART_NUM_0, buf, n, 1);
#else
    return usb_serial_jtag_read_bytes(buf, n, 1);
#endif
}

static void io_write(const char *buf, int n) {
#if ITCH_USE_UART0
    uart_write_bytes(UART_NUM_0, buf, n);
#else
    usb_serial_jtag_write_bytes(buf, n, pdMS_TO_TICKS(200));
#endif
}

static void out(const char *fmt, ...) {
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 1) n = sizeof(line) - 1;
    if (n > 0) io_write(line, n);
}

/* ------------------------------------------------------------ stats */

static int type_index(char t) {
    for (int i = 0; i < N_TYPES; i++)
        if (TYPES[i] == t)
            return i;
    return -1;
}

static void stat_add(stat_t *s, uint32_t cyc) {
    if (s->count == 0 || cyc < s->min) s->min = cyc;
    if (cyc > s->max) s->max = cyc;
    s->count++;
    s->sum += cyc;
    uint32_t bin = cyc / HIST_BIN;
    if (bin < HIST_BINS) s->hist[bin]++;
    else s->over++;
}

/* Upper edge of the bin holding the given percentile (0-100). */
static uint32_t stat_pct(const stat_t *s, uint32_t pct) {
    uint64_t target = ((uint64_t)s->count * pct + 99) / 100;
    uint64_t seen = 0;
    for (uint32_t b = 0; b < HIST_BINS; b++) {
        seen += s->hist[b];
        if (seen >= target && target > 0)
            return (b + 1) * HIST_BIN;
    }
    return s->max;
}

static uint32_t measure_overhead(void) {
    uint32_t best = UINT32_MAX;
    for (int i = 0; i < 1000; i++) {
        uint32_t t0 = esp_cpu_get_cycle_count();
        uint32_t t1 = esp_cpu_get_cycle_count();
        if (t1 - t0 < best) best = t1 - t0;
    }
    return best;
}

static void reset_run(uint16_t locate) {
    book_init(&book, locate);
    quote_init(&quote);
    memset(stats, 0, sizeof(stats));
    memset(&qstat, 0, sizeof(qstat));
    qcheck = BOOK_CHECK_INIT;
    n_quotes = 0;
    n_msgs = n_other = n_errors = peak_orders = n_updates = 0;
    check = BOOK_CHECK_INIT;
    out("READY locate=%u order_cap=%u\n", locate, (unsigned)BOOK_ORDER_CAP);
}

static void report(void) {
    book_top_t t = book_top(&book);
    out("BEGIN\n");
    out("CPU_HZ 160000000\n");
    out("OVERHEAD %" PRIu32 "\n", timer_overhead);
    out("MSGS %" PRIu32 "\n", n_msgs);
    out("OTHER %" PRIu32 "\n", n_other);
    for (int i = 0; i < N_TYPES; i++) {
        const stat_t *s = &stats[i];
        if (!s->count) continue;
        out("STAT %c %" PRIu32 " min %" PRIu32 " p50 %" PRIu32 " p99 %" PRIu32
               " max %" PRIu32 " sum %" PRIu64 "\n",
               TYPES[i], s->count, s->min, stat_pct(s, 50), stat_pct(s, 99),
               s->max, s->sum);
    }
    if (qstat.count)
        out("STAT Q %" PRIu32 " min %" PRIu32 " p50 %" PRIu32 " p99 %" PRIu32
               " max %" PRIu32 " sum %" PRIu64 "\n",
               qstat.count, qstat.min, stat_pct(&qstat, 50), stat_pct(&qstat, 99),
               qstat.max, qstat.sum);
    out("QUOTE %" PRIu32 " %" PRIu32 "\n", quote.bid_px, quote.ask_px);
    out("QCHECK %08" PRIx32 " %" PRIu32 "\n", qcheck, n_quotes);
    out("TOP %" PRIu32 " %" PRIu32 " %" PRIu32 " %" PRIu32 "\n",
           t.bid_px, t.bid_qty, t.ask_px, t.ask_qty);
    out("CHECK %08" PRIx32 " %" PRIu32 "\n", check, n_updates);
    out("ORDERS %" PRIu32 " peak %" PRIu32 "\n", book.n_orders, peak_orders);
    out("ERR %" PRIu32 "\n", n_errors);
    out("DONE\n");
}

/* ------------------------------------------------------------ messages */

static void handle_message(const uint8_t *buf, uint16_t len) {
    itch_msg_t m;
    n_msgs++;

    uint32_t t0 = esp_cpu_get_cycle_count();
    int r = itch_decode(buf, len, &m);
    int a = (r == 1) ? book_apply(&book, &m) : BOOK_IGNORED;
    uint32_t t1 = esp_cpu_get_cycle_count();
    book_top_t top = { 0, 0, 0, 0 };
    int qc = 0;
    if (a == BOOK_CHANGED) {
        top = book_top(&book);
        qc = quote_update(&quote, top);
    }
    uint32_t t2 = esp_cpu_get_cycle_count();

    if (r < 0) { n_errors++; return; }
    if (r == 0) { n_other++; return; }

    uint32_t cyc = t1 - t0;
    cyc = (cyc > timer_overhead) ? cyc - timer_overhead : 0;
    int ti = type_index(m.type);
    if (ti >= 0) stat_add(&stats[ti], cyc);

    if (qc) {
        uint32_t qcyc = t2 - t0;
        qcyc = (qcyc > timer_overhead) ? qcyc - timer_overhead : 0;
        stat_add(&qstat, qcyc);
        qcheck = quote_check_update(qcheck, quote);
        n_quotes++;
    }

    if (a == BOOK_CHANGED) {
        check = book_check_update(check, top);
        n_updates++;
        if (book.n_orders > peak_orders) peak_orders = book.n_orders;
    } else if (a < 0) {
        n_errors++;
    }
}

/* Byte-stream framer: [len_hi len_lo][len bytes] ... */
enum { ST_HDR, ST_BODY, ST_CFG, ST_SKIP };
static int      st = ST_HDR;
static uint8_t  hdr[2], body[MAX_MSG];
static uint16_t need, got;

static void feed(const uint8_t *p, int n) {
    for (int i = 0; i < n; i++) {
        uint8_t b = p[i];
        switch (st) {
        case ST_HDR:
            hdr[got++] = b;
            if (got < 2) break;
            got = 0;
            need = (uint16_t)((hdr[0] << 8) | hdr[1]);
            if (need == 0x0000)      { report(); }
            else if (need == 0xFFFF) { st = ST_CFG; need = 2; }
            else if (need > MAX_MSG) { st = ST_SKIP; n_errors++; }
            else                     { st = ST_BODY; }
            break;
        case ST_BODY:
            body[got++] = b;
            if (got == need) { handle_message(body, need); got = 0; st = ST_HDR; }
            break;
        case ST_CFG:
            body[got++] = b;
            if (got == 2) { reset_run((uint16_t)((body[0] << 8) | body[1])); got = 0; st = ST_HDR; }
            break;
        case ST_SKIP:
            if (--need == 0) st = ST_HDR;
            break;
        }
    }
}

/* ------------------------------------------------------------ main */

void app_main(void)
{
    io_init();
    timer_overhead = measure_overhead();
    reset_run(1);

    static uint8_t rx[512];
    for (;;) {
        int n = io_read(rx, sizeof(rx));
        if (n > 0) feed(rx, n);
    }
}
