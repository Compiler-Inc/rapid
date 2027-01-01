func f1<T>(_ t: T.Type = Never.self, x: Int) -> String { "\(T.self) \(x)" }
func f2(_ t: (some Hashable & Sendable).Type = Never.self, x: Int) -> String { "\(t) \(x)" }
func f3<T>(_ t: T = 5, x: Int) -> String { "\(T.self) \(t) \(x)" }
func f4<T: Collection>(_ t: T = [1, 2], x: T.Element? = nil) -> String { "\(T.self) \(t.count)" }
struct W { var s: String; init(id: (some Hashable).Type = Int.self, e: Int) { s = "\(id) \(e)" }; init<K: Hashable>(k: K = "a") { s = "\(K.self)" } }
func all() -> [String] { [f1(x: 1), f1(Int.self, x: 2), f2(x: 3), f2(String.self, x: 4), f3(x: 5), f3("a", x: 6), f4(), f4(Set(["a"])), W(e: 7).s, W(id: Bool.self, e: 8).s, W().s, W(k: 1).s] }
