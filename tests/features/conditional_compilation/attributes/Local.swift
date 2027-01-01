func useAll() -> [Int] {
    var a = 1
    bump(&a)
    #if swift(>=6)
    @discardableResult
    #endif
    func inner(_ y: Int) -> Int { a += y; return a }
    inner(5)
    return [a, Box.make().size()]
}
@MainActor func useModel() -> Int {
    let m = Model()
    m.add(4)
    return m.value
}
