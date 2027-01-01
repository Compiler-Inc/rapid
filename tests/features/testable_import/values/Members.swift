@testable import Lib

func members() {
    var pair = Pair(a: 2)
    pair.a += 1
    print(pair.a, pair.b, Pair(a: 5, b: "z").b)
    var counted = Counted()
    counted.step()
    print(counted.count, counted.steps)
    print(3.squared, String.mark, largest([1, 4, 2]) ?? 0)
}
