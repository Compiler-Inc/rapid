open class Counter {
    open let value = 7
    open static func scale() -> Int { return 3 }
}
public final class Reading {
    open func read(_ counter: Counter) -> Int {
        return counter.value * Counter.scale()
    }
}
print(Reading().read(Counter()))
