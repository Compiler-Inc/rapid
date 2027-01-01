func pick<T>(_ t: T) -> String { "any" }
func pick<T: Shown>(_ t: T) -> String { "shown" }

// Frame asks that Row<T> is Shown, so T is, and the better overload is the one for Shown.
func one<T>(_ f: Frame<Row<T>>, _ t: T) -> String { pick(t) }
func two<T>(_ f: Frame<Row<Row<T>>>, _ t: T) -> String { pick(t) }
func rows<T>(_ r: Rows<[Row<T>], T>, _ t: T) -> String { pick(t) }
func free<T>(_ r: Row<T>, _ t: T) -> String { pick(t) }
