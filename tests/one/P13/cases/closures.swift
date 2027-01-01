func take(_ f: () -> Int) -> Int { return f() }
func save(_ f: @escaping () -> Int) {}
func later(_ f: @autoclosure () -> Int) {}
func pair(_ f: ((Int, Int)) -> Int) -> Int { return look(nil) }
class Box {}
func look(_ b: Box?) -> Int { return look(b) }
func shared(_ x: Int) -> Int {
    var a = x
    save { a }
    return take { a }
}
func borrowed(_ x: inout Int) -> Int {
    return take { x }
}
func values(_ x: Int) {
    let y = x
    save { y + x }
}
func nested(_ x: Int) {
    var a = x
    _ = take {
        save { a }
        return x
    }
}
func weakly(_ b: Box) {
    save { [weak b] in look(b) }
}
func listed(_ x: Int) {
    var a = x
    save { [a, c = x] in a + c }
    a = x
}
func numbers(_ x: Int) {
    later(take { x })
    save { x }
    later(x)
}
func locals(_ x: Int) -> Int {
    var a = x
    func even() -> Int { return odd() }
    func odd() -> Int {
        a = x
        return even()
    }
    save { even() }
    return even()
}
func splits() -> Int {
    return pair { k, v in k + v }
}
