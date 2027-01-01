struct Outer {
    static let z = 40
    static func up() -> Int { 41 }
    var n = 1
    func m(count: Int, by step: Int) -> String {
        let text = "outer"
        func helper(_ a: Int) -> Int { a + 100 }
        struct L {
            var count: Int
            var text: String
            var step: (Int) -> Int
            func helper(_ a: Int) -> Int { a * 2 }
            func all() -> String { "\(count) \(text) \(step(3)) \(helper(4))" }
            mutating func add() { count += 1; text = text + "!" }
            var opt: Int? = 5
            func bind() -> Int { if let opt { return opt + count }; return 0 }
            static func make() -> L { L(count: 9, text: "made", step: { $0 }) }
        }
        var l = L(count: 7, text: "inner", step: { $0 * 10 })
        l.add()
        return l.all() + " \(l.bind()) " + L.make().all() + " \(count) \(step) \(text) \(helper(1))"
    }
}
