#include "quote.h"

void quote_init(quote_t *q) {
    q->bid_px = 0;
    q->ask_px = 0;
}

int quote_update(quote_t *q, book_top_t t) {
    quote_t n = { 0, 0 };
    if (t.bid_px && t.ask_px && t.ask_px > t.bid_px) {
        uint32_t spread = t.ask_px - t.bid_px;
        if (spread >= QUOTE_IMPROVE_AT * QUOTE_TICK) {
            n.bid_px = t.bid_px + QUOTE_TICK;
            n.ask_px = t.ask_px - QUOTE_TICK;
        } else {
            n.bid_px = t.bid_px;
            n.ask_px = t.ask_px;
        }
    }
    if (n.bid_px == q->bid_px && n.ask_px == q->ask_px)
        return 0;
    *q = n;
    return 1;
}

static uint32_t fnv32(uint32_t h, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) {
        h ^= (v >> s) & 0xFFu;
        h *= 16777619u;
    }
    return h;
}

uint32_t quote_check_update(uint32_t h, quote_t q) {
    h = fnv32(h, q.bid_px);
    return fnv32(h, q.ask_px);
}
