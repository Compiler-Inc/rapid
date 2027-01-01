/// Nested types that hide Int, String, Array and Optional inside this namespace.
enum Shop {
    struct Int {
        var cents: Swift.Int
        static func + (a: Int, b: Int) -> Int { Int(cents: a.cents + b.cents + 1) }
    }
    struct String {
        var count: Swift.String
        var isEmpty: Swift.String { count + "?" }
    }
    struct Array {
        var count: Int
        func append(_ more: Int) -> Array { Array(count: count + more) }
    }
    enum Optional { case none, some, many }

    static func total() -> Swift.String {
        let cart = Array(count: Int(cents: 5)).append(Int(cents: 7))
        let name = String(count: "three")
        let kinds: [Optional] = [.none, .some, .many]
        return "\(cart.count.cents) \(name.isEmpty) \(kinds.count) \(kinds[2] == .many)"
    }
}

func plain() -> Int { [1, 2].count + "abc".count }
