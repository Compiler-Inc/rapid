// The source of local.tt: functions in functions, called, called before they are declared, used as values.
class Box {}
func use(_ f: @escaping (Int) -> Int) {}
func calls(_ n: Int, _ b: Box) -> Int {
    func inner(_ x: Int) -> Int { _ = b; return n }
    use(inner)
    return inner(n)
}
func counter(_ n: Int) -> Int {
    var count = n
    func step(_ x: Int) -> Int { count = x; return again(x) }
    func again(_ x: Int) -> Int { return step(x) }
    return step(n)
}
func general<T>(_ t: T) -> T {
    func give() -> T { t }
    return give()
}
func alone(_ n: Int) -> Int {
    func same(_ x: Int) -> Int { x }
    use(same)
    return same(n)
}
