a `Shared` value is mutated while a borrow into it is live (made at shared_hold_view_ctor.kama:20) — the mutation may free what the borrow points into (shared_hold_view_ctor.kama:9)
