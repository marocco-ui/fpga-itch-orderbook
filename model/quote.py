"""Quoting rule, mirrored from esp32/src/quote.c.

A latency demo, not a strategy:
  one side of the book empty  -> pull the quote (bid = ask = 0)
  spread >= 3 ticks           -> improve both sides by 1 tick
  spread  < 3 ticks           -> join the best bid and best ask
A tick is 100 ($0.01 with 4 implied decimals).
"""

from __future__ import annotations

from typing import Tuple

from book import Top

TICK = 100
IMPROVE_AT = 3


def quote(t: Top) -> Tuple[int, int]:
    if t.bid_px and t.ask_px and t.ask_px > t.bid_px:
        if t.ask_px - t.bid_px >= IMPROVE_AT * TICK:
            return t.bid_px + TICK, t.ask_px - TICK
        return t.bid_px, t.ask_px
    return 0, 0
