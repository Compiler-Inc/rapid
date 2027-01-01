enum Side { case left, right, top }

func has(_ name: String?, _ part: Substring, _ number: Double) {
    print(["a", "b"].contains(name), ["a", "b"].firstIndex(of: name) as Any)
    print(["a", "b"].contains(part), ["x", "b"].firstIndex(of: part) as Any)
    print([1, 2].contains(number), [1, 2, 3].lastIndex(of: number) as Any)
}

func sides(_ side: Side, _ maybe: Side?) {
    print([.left, .right].contains(side), [.left, .top].firstIndex(of: side) as Any)
    print([.left, .right].contains(maybe), [side, .top].contains(maybe))
}

/* Alone the literal is a list of Int, and that is what it stays wherever the call can be made with it. */
func sums(_ start: Double, _ whole: Int) {
    print([1, 2].reduce(start) { $0 + Double($1) })
    print([1, 2].reduce(0.5) { sum, item in show(item); return sum + 1 })
    print([1, 2].contains(whole), [whole, 4].contains(4), ["a", "b"].joined(separator: "-"))
    print([1, 2].starts(with: [1]), [[1], [2]].contains([whole]))
}

func show<T>(_ value: T) { print(T.self, value) }
