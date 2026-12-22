a `ref T` result is a writable place, and this one is in a `comptime` constant, which is stored read-only. Return `const ref T` instead
