// A literal takes the Optional that an operator in the closure asks for, unless another use there does not allow that.
func folded<T, U>(_ list: [T], _ start: U, _ step: (U, T) -> U) -> String { "\(U.self) \(list.reduce(start, step))" }

func pair<T, U>(_ x: T, _ y: U, _ test: (T, U) -> Bool) -> String { "\(T.self) \(U.self) \(test(x, y))" }

func triple<T, U>(_ x: T, _ y: U, _ z: U, _ test: (T, U) -> Bool) -> String { "\(U.self) \(test(x, y)) \(test(x, z))" }

func literals(n: Int?, text: String?, x: Double?, flag: Bool?, letter: Character?, list: [Int]?) {
    let one = 1
    print(folded([n, 2], 0) { $1 == $0 ? 1 : 2 }, folded([n], 0) { a, b in b == a ? 1 : 2 })
    print(folded([text], "a") { $1 == $0 ? "b" : "c" }, folded([x], 0) { $1 == $0 ? 1 : 2 })
    print(folded([1.5, 2], 0) { $0 + $1 }, folded(["a", "b"], "") { $0 + $1 }, folded([1, 2], []) { $0 + [$1] })
    print(pair(n, 1) { $0 == $1 }, pair(n, 1) { a, b in a == b }, pair(n, 1) { a, b in return a == b })
    print(pair(n, 1) { a, b in let c = a == b; return c })
    print(pair(text, "a") { $1 == $0 }, pair(text, "a\(one)") { $0 == $1 }, pair(x, 1) { $1 == $0 })
    print(pair(n, 1) { $0 == $1 && $1 > 0 }, pair(n, 1) { $0 == $1 + 1 }, pair(n, -1) { $0 != $1 })
    print(pair(letter, "a") { $0 == $1 }, pair(letter ?? "b", "a") { $0 == $1 }, pair(flag, true) { $0 == $1 })
    print(pair(list, [1]) { $0 == $1 }, pair(list ?? [], [1]) { $0 == $1 }, pair([x ?? 1], [1]) { $0 == $1 })
    print(triple(n, 1, 2) { $0 == $1 }, triple(n, 1, one) { $0 == $1 }, pair(n, one) { $0 == $1 })
    print(pair("a", text) { $0 == $1 }, pair(1, x) { $0 == $1 }, pair(n as Any, 1) { ($0 as? Int) == $1 })
}
