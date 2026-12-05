/*
 * Quoting layer: turns the top of book into our own bid and ask.
 *
 * This is a latency demo, not a money-making strategy. The rule is kept
 * simple so the Python model (model/quote.py) can check every quote:
 *
 *   one side of the book empty  -> pull the quote (bid = ask = 0)
 *   spread >= 3 ticks           -> improve both sides by 1 tick
 *   spread  < 3 ticks           -> join the best bid and best ask
 *
 * A tick is $0.01, which is 100 in ITCH's 4-implied-decimal prices.
 * quote_update() returns 1 only when the quote actually changes, which is
 * when a real system would send an order to the exchange.
 */
#ifndef QUOTE_H
#define QUOTE_H

#include <stdint.h>
#include "book.h"

#define QUOTE_TICK       100u
#define QUOTE_IMPROVE_AT 3u      /* spread in ticks needed to improve */
#define QUOTE_SIZE       100u    /* shares on each side */

typedef struct {
    uint32_t bid_px, ask_px;     /* 0 when pulled */
} quote_t;

void quote_init(quote_t *q);

/* Recompute from the top of book. Returns 1 if the quote changed. */
int quote_update(quote_t *q, book_top_t t);

/* FNV-1a over (bid_px, ask_px), big-endian, same as book_check_update. */
uint32_t quote_check_update(uint32_t h, quote_t q);

#endif
