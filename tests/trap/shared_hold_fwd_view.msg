a `Shared` value is mutated while a borrow into it is live (made at shared_hold_fwd_view.kama:13) — the mutation may free what the borrow points into (shared_hold_fwd_view.kama:8)
