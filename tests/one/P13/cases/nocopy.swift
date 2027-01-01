struct Handle: ~Copyable {}
func save(_ f: @escaping () -> Int)
func handle() -> Handle
func peek(_ h: borrowing Handle) -> Int
func size<T: ~Copyable>(_ x: borrowing T) -> Int
func plain() { let h = handle(); save { peek(h) } }
func generic<T: ~Copyable>(_ m: () -> T) { let h = m(); save { size(h) } }
func copied<T>(_ m: () -> T) { let h = m(); save { size(h) } }
