`a` is a `std::concurrent::SharedLockGuard<Counter>`, which closes its window when it is dropped, so it is the alias of one `borrow` and cannot be assigned another
