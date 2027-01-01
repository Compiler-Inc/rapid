import Foundation

class Counter: NSObject {
    private var count = 0
    @objc dynamic func add(_ n: Int) { count += n }
    @objc dynamic func total() -> Int { count }
    @objc dynamic func isAbove(_ limit: Double) -> Bool { Double(count) > limit }
    @objc dynamic func larger(_ other: Counter?) -> Counter { other.map { $0.total() > total() ? $0 : self } ?? self }
}

class DoubleCounter: Counter {
    override func add(_ n: Int) { super.add(n * 2) }
}

class Plain {
    var number = 5
    @objc dynamic func five() -> Int { number }
}

func show(_ n: Int) { print(n) }
func show(_ b: Bool) { print(b) }
