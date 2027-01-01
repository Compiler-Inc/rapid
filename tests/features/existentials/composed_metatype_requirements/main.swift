protocol First { init() }
protocol Second { static var index: Int { get } }
extension First where Self: Second {
    static func number() -> Int { index }
}
struct Present: First, Second { static var index: Int { 7 } }
struct Absent: First {}
func check<T>(_ t: T.Type) -> Int {
    if let kind = T.self as? any (First & Second).Type { return kind.number() }
    return -1
}
print(check(Present.self), check(Absent.self))
