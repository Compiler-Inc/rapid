public protocol Meter {
    var count: Int { get set }
    var doubled: Int { get set }
    mutating func add(_ delta: Int)
    subscript(_ index: Int) -> Int { get set }
    mutating func exchange(with other: inout Int)
}

public struct SimpleMeter: Meter {
    public var count: Int
    public var slot0: Int
    public var slot1: Int

    public init(count: Int, slot0: Int = 10, slot1: Int = 20) {
        self.count = count
        self.slot0 = slot0
        self.slot1 = slot1
    }

    public var doubled: Int {
        get { count * 2 }
        set { count = newValue / 2 }
    }

    public mutating func add(_ delta: Int) {
        count += delta
    }

    public subscript(_ index: Int) -> Int {
        get { index == 0 ? slot0 : slot1 }
        set {
            if index == 0 { slot0 = newValue } else { slot1 = newValue }
        }
    }

    public mutating func exchange(with other: inout Int) {
        let tmp = count
        count = other
        other = tmp
    }
}

public final class Holder {
    public var meter: any Meter = SimpleMeter(count: 1)
    public var extra: Int = 100

    public init() {}

    public func readCount() -> Int {
        meter.count
    }

    public func pickSlot() -> Int {
        meter.count % 2
    }

    public func runAll() -> String {
        meter.count = readCount() + 2
        meter.add(readCount() + 1)
        meter.doubled = readCount() * 4
        meter[pickSlot()] = readCount() + 50
        let before = meter.count
        meter.exchange(with: &extra)
        return "\(before) \(meter.count) \(extra) \(meter[0]) \(meter[1])"
    }
}

public func runCaptured() -> String {
    var box: any Meter = SimpleMeter(count: 3)
    let peek = { box.count }
    box.count = peek() + 4
    box.add(peek())
    box[peek() % 2] = peek() + 10
    return "\(box.count) \(box[0]) \(box[1])"
}
