#pragma once
#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "bt/types.hpp"

namespace bt {

// Average-cost position accounting. Invariant: equity == realized + unrealized - fees.
struct Portfolio {
    Qty position = 0;
    double cash = 0.0, avg_price = 0.0, realized = 0.0, fees = 0.0;
    Qty volume = 0;

    void fill(Side side, Qty qty, double px, double fee) {
        const Qty signed_qty = sign(side) * qty;
        cash -= static_cast<double>(signed_qty) * px + fee;
        fees += fee;
        volume += qty;
        const Qty next = position + signed_qty;
        if (position == 0 || (position > 0) == (signed_qty > 0)) {
            avg_price = (avg_price * static_cast<double>(std::llabs(position)) +
                         px * static_cast<double>(qty)) / static_cast<double>(std::llabs(next));
        } else {
            const Qty closed = std::min<Qty>(qty, std::llabs(position));
            realized += static_cast<double>(closed) * (px - avg_price) * (position > 0 ? 1 : -1);
            if (next == 0) avg_price = 0.0;
            else if ((next > 0) != (position > 0)) avg_price = px;  // flipped
        }
        position = next;
    }
    double unrealized(double mark) const { return static_cast<double>(position) * (mark - avg_price); }
    double equity(double mark) const { return cash + static_cast<double>(position) * mark; }
};

}  // namespace bt
