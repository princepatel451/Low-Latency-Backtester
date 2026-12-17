"""Latency sensitivity study plus a custom Python strategy."""
import time

import numpy as np
import lle

events = lle.generate(500_000, seed=1)

print("order latency (us) -> market-maker PnL, fills")
for us in (0, 50, 500, 5000):
    cfg = lle.Config()
    cfg.order_latency = us * 1000
    r = lle.run(events, lle.MarketMaker(), cfg)
    print(f"  {us:>5} -> {r.pnl:10.2f}  {len(r.fills)}")


class Breakout(lle.Strategy):
    def __init__(self, window=2000):
        super().__init__()
        self.mids = np.zeros(window)
        self.n, self.live = 0, 0

    def on_market(self, s, gw):
        if not s.valid:
            return
        i = self.n % len(self.mids)
        if self.n >= len(self.mids) and not self.live and gw.position == 0:
            if s.mid > self.mids.max():
                self.live = gw.submit(lle.Side.Buy, lle.OrderType.IOC, 10, s.ask)
            elif s.mid < self.mids.min():
                self.live = gw.submit(lle.Side.Sell, lle.OrderType.IOC, 10, s.bid)
        elif self.n >= len(self.mids) and not self.live:
            pos, mean = gw.position, self.mids.mean()
            if (pos > 0 and s.mid < mean) or (pos < 0 and s.mid > mean):
                side = lle.Side.Sell if pos > 0 else lle.Side.Buy
                self.live = gw.submit(side, lle.OrderType.Market, abs(pos))
        self.mids[i] = s.mid
        self.n += 1

    def on_report(self, r, gw):
        if r.terminal and r.id == self.live:
            self.live = 0


t = time.perf_counter()
r = lle.run(events, Breakout())
dt = time.perf_counter() - t
print(f"\nPython strategy: pnl={r.pnl:.2f} fills={len(r.fills)} ({len(events)/dt/1e6:.2f} M events/s)")
