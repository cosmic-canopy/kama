a `Shared` value is mutated while a borrow into it is live (made at shared_hold_freefn_view.kama:11) — the mutation may free what the borrow points into (shared_hold_freefn_view.kama:8)
