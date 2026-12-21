a `Shared` value is mutated while a borrow into it is live (made at shared_hold_inner.kama:12) — the mutation may free what the borrow points into (shared_hold_inner.kama:8)
