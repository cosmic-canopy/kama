`spawn fiber read(…)` lends `this.items`, in an object a `Shared` may hold, to a fiber that waits (`read` -> `std::time::sleep`
