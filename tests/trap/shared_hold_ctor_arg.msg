a `Shared` value is mutated while a borrow into it is live (made at shared_hold_ctor_arg.kama:13) — the mutation may free what the borrow points into (shared_hold_ctor_arg.kama:8)
