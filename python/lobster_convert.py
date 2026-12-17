"""Convert a LOBSTER message file to the engine's CSV format.

usage: python lobster_convert.py messages.csv out.csv [price_units_per_tick=100]

Hidden executions and halts are skipped. Orders that rested before the file
starts have no Add message, so later messages for them are ignored by the book
(counted in Result.bad_events). Treat early results with care.
"""
import csv
import sys


def convert(src, dst, unit=100):
    kinds = {"1": "A", "2": "R", "3": "R", "4": "T"}
    with open(src, newline="") as f, open(dst, "w") as out:
        for row in csv.reader(f):
            t, kind, oid, size, price, direction = row[:6]
            if kind not in kinds:
                continue
            sec, _, frac = t.partition(".")
            ns = int(sec) * 1_000_000_000 + int(frac.ljust(9, "0")[:9])
            ticks, rem = divmod(int(price), unit)
            if rem:
                raise ValueError(f"price {price} is not a multiple of {unit}")
            side = "B" if direction == "1" else "S"
            out.write(f"{ns},{kinds[kind]},{oid},{side},{ticks},{size}\n")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    convert(sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 100)
