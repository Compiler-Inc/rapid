typealias Local = ~Escapable
func size<T: Local>(_ value: borrowing T) -> Int where T: ~Escapable { MemoryLayout<T>.size }
func count<T: Local, U>(_ a: borrowing T, _ b: U) -> Int where U: Escapable { size(a) + size(b) }
