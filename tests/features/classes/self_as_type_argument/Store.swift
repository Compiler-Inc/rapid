/// Each function says which type it was given.
protocol Numbered { init(_ n: Int) }
func says<T>(_ t: T) -> String { "\(T.self)" }
func named<T>(of t: T.Type, _ n: Int = 0) -> String { "\(T.self)\(n)" }
func both<T>(_ t: T, _ u: T) -> String { "\(T.self)" }
struct Store {
    var log: [String] = []
    mutating func add<T>(_ t: T) { log.append("\(T.self)") }
    func make<T: Numbered>(_ t: T.Type) -> T { t.init(7) }
    func same<T>(_ t: T) -> T { t }
    func pair<T, U>(_ t: T, _ u: U) -> (T, U) { (t, u) }
    func list<T>(_ t: T...) -> [T] { t }
    func maybe<T>(_ t: T?) -> String { "\(T.self)" }
    subscript<T>(_ t: T.Type) -> String { "\(T.self)" }
}
func pause() async { await Task.yield() }
