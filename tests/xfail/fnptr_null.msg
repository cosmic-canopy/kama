`Fn` is never null in safe code, so argument `f` cannot be `null` — calling it would call address 0. Bind a function, or use `Optional<Fn>` to model absence
