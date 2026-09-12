#include "alpha/MicropriceMomentum.hpp"

namespace lb::alpha {

MicropriceMomentum::MicropriceMomentum(std::size_t lookback)
    : lookback_(lookback > 0 ? lookback : 1), history_(lookback_, 0.0) {}

double MicropriceMomentum::compute(const orderbook::OrderBook& book) noexcept {
    double mp;
    if (!book.microprice(mp)) return 0.0;

    double momentum = 0.0;
    if (samples_seen_ >= lookback_) {
        // history_[pos_] still holds the value from exactly `lookback_`
        // events ago (it is about to be overwritten below).
        momentum = mp - history_[pos_];
    }

    history_[pos_] = mp;
    pos_ = (pos_ + 1) % lookback_;
    if (samples_seen_ < lookback_) ++samples_seen_;

    return momentum;
}

} // namespace lb::alpha
