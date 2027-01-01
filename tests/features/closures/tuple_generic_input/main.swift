func input<T, U>(_ f: (T) -> U) { print(T.self) }
func tick() -> Bool { true }

input(tick)
input { (x: Int, y: String) in x }
