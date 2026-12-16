This one (a window over `this.xs`) reaches `std::concurrent::Fiber<int32>::join` -> `std::concurrent::Fiber<int32>::ended` -> a fiber's join, which switches fibers
