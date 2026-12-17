This one (a window over `this.xs`) reaches `std::fs::File::read` -> a fiber's wait on a `File` (a pipe, a FIFO, a terminal), which switches fibers
