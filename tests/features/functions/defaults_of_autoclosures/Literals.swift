// Literals have their usual types before the call says anything.
func text<T>(_ t: T = "text", times: Int = 2) -> String { "\(T.self) \(t) \(times)" }
func many<T>(_ a: [T] = [1, 2, 3]) -> String { "\(T.self) \(a)" }
func table<K, V>(_ a: [K: V] = ["a": 1.5]) -> String { "\(K.self) \(V.self) \(a)" }
func made<T>(_ f: () -> T = { 4 }) -> String { "\(T.self) \(f())" }
func both<T, U>(_ p: (T, U) = (1, "u")) -> String { "\(T.self) \(U.self) \(p)" }
