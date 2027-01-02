a `Shared` value is mutated while a borrow into it is live (made at shared_object_write_reseats.kama:11) — the mutation may free what the borrow points into (shared_object_write_reseats.kama:8)
