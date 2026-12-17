import numpy as np
import lle

events = lle.generate(100_000, seed=5)
assert events.dtype == lle.event_dtype and len(events) == 100_000


class BuyOnce(lle.Strategy):
    def __init__(self):
        super().__init__()  # required by pybind11
        self.sent, self.reports = False, []

    def on_market(self, snap, gw):
        if snap.valid and not self.sent:
            self.sent = gw.submit(lle.Side.Buy, lle.OrderType.Market, 3) > 0

    def on_report(self, report, gw):
        self.reports.append(report.status)


s = BuyOnce()
r = lle.run(events, s)
assert r.position == 3 and r.fills["qty"].sum() == 3
assert s.reports[-1] == lle.Status.Filled

a, b = lle.run_parallel(events, [lle.MarketMaker(), lle.MarketMaker()], threads=2)
assert a.pnl == b.pnl == lle.run(events, lle.MarketMaker()).pnl
assert np.isclose(a.pnl, a.realized + a.unrealized - a.fees)

try:
    lle.run(events[::-1].copy(), lle.MarketMaker())
    raise AssertionError("out-of-order data accepted")
except ValueError:
    pass


class Broken(lle.Strategy):
    def on_market(self, snap, gw):
        raise RuntimeError("boom")


try:
    lle.run(events, Broken())
    raise AssertionError("exception swallowed")
except RuntimeError:
    pass
print("python tests passed")
