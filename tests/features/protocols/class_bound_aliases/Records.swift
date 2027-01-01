protocol Collector: AnyObject {
    typealias Count = Int
    typealias Buffer = Array
    func record(_ count: Count)
}

protocol Meter: Collector {}

typealias Reading = Meter.Count
typealias History = Collector.Buffer<Reading>

final class Counter: Meter {
    private(set) var values: History = []

    func record(_ count: Collector.Count) {
        values.append(count)
    }
}

func feed(_ counter: any Meter, values: History) {
    for value in values {
        counter.record(value)
    }
}
