#pragma once
#include "orderbook/OrderBook.hpp"

// IAlphaSignal<Derived> -- CRTP-based static interface for pluggable
// alpha signals (OrderFlowImbalance, BookImbalance, MicropriceMomentum).
//
// WHY NOT A CLASSIC VIRTUAL INTERFACE: `struct IAlphaSignal { virtual
// double compute(const OrderBook&) = 0; };` would let callers hold a
// std::vector<IAlphaSignal*> and swap implementations at runtime for
// free. But every compute() call then goes through a vtable: an extra
// memory indirection the branch predictor can mispredict, and a hard
// boundary the compiler cannot see through to inline compute() into its
// caller -- which matters here because compute() runs once per relevant
// order-book event, squarely on the hot path this project is built
// around measuring.
//
// CRTP buys the same "pluggable signal" ergonomics at compile time
// instead: SignalRunner<OrderFlowImbalance> and
// SignalRunner<BookImbalance> are distinct, statically-resolved types,
// so a call to on_book_update() compiles to a direct (non-virtual) call
// -- and, with LTO or same-TU usage, is eligible for full inlining. The
// cost is the mirror image of the benefit: signals can no longer be
// swapped behind a single runtime pointer, and each signal type needs
// its own instantiation at every call site (more generated code,
// resolved at compile time instead of runtime).
//
// A tagged union (std::variant<OrderFlowImbalance, BookImbalance,
// MicropriceMomentum> dispatched via std::visit) is an equally valid
// alternative that keeps *some* runtime flexibility (which signal is
// "active" can change at runtime) while still avoiding a vtable -- it
// was not the one chosen here, but is worth knowing as the other
// standard answer to "pluggable, non-virtual" in C++.
namespace lb::alpha {

template <typename Derived>
class IAlphaSignal {
public:
    // Called once per relevant order-book event. Returns the signal's
    // current value; by convention, 0.0 means "not enough book history
    // yet" rather than NaN, so callers never need a NaN check.
    inline double on_book_update(const orderbook::OrderBook& book) noexcept {
        return static_cast<Derived*>(this)->compute(book);
    }

    inline const char* name() const noexcept {
        return static_cast<const Derived*>(this)->name_impl();
    }
};

} // namespace lb::alpha
