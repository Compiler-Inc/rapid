enum Failure: Error { case bad }

func fetch(_ mode: Int) throws -> String? {
    switch mode {
    case 0: throw Failure.bad
    case 1: return nil
    case 2: return ""
    default: return "ok"
    }
}

func nonEmpty(_ mode: Int) -> String? {
    (try? fetch(mode)).flatMap { $0?.isEmpty == false ? $0 : nil }
}

func distinguish(_ mode: Int) -> String {
    let value = (try? fetch(mode)).flatMap { $0?.isEmpty == true ? "empty" : ($0 ?? "was-nil") }
    return value ?? "threw"
}

func coalesced(_ mode: Int) -> String {
    (try? fetch(mode)).flatMap { $0.map { $0.isEmpty ? "empty" : $0 } ?? "was-nil" } ?? "threw"
}

protocol Producer {
    associatedtype Item
    mutating func produce() throws -> Item?
}

struct StepProducer: Producer {
    var mode: Int
    mutating func produce() throws -> String? {
        try fetch(mode)
    }
}

func forwardItem<P: Producer, Element>(_ producer: P) -> Element? where P.Item == Element {
    var copy: P? = producer
    return try? copy?.produce()
}

func fetchDouble<T>(_ value: T, _ mode: Int) throws -> T?? {
    switch mode {
    case 0: throw Failure.bad
    case 1: return nil
    case 2: return .some(nil)
    default: return .some(.some(value))
    }
}

func forwardDouble<T>(_ value: T, _ mode: Int) -> T?? {
    return try? fetchDouble(value, mode)
}

func describeDouble(_ value: String??) -> String {
    guard let outer = value else { return "outer-nil" }
    guard let inner = outer else { return "inner-nil" }
    return inner
}
