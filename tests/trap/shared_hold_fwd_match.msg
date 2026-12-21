a `Shared` value is mutated while a borrow into it is live (made at shared_hold_fwd_match.kama:14) — the mutation may free what the borrow points into (shared_hold_fwd_match.kama:7)
