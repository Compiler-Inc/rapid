public protocol Alpha {
    func label() -> String
}

public protocol Beta {
    func extra() -> Int
}

public final class Sink {
    public var log: [String] = []

    public func emit(_ value: any Alpha) {
        log.append("A:\(value.label())")
    }

    public func emit(_ value: any Alpha & Beta) {
        log.append("AB:\(value.label()):\(value.extra())")
    }
}

public final class ReverseSink {
    public var log: [String] = []

    public func emit(_ value: any Alpha & Beta) {
        log.append("AB:\(value.label()):\(value.extra())")
    }

    public func emit(_ value: any Alpha) {
        log.append("A:\(value.label())")
    }
}

struct AlphaItem: Alpha {
    let name: String
    func label() -> String { name }
}

struct BothItem: Alpha, Beta {
    let name: String
    let code: Int
    func label() -> String { name }
    func extra() -> Int { code }
}

struct Forwarder<T: Alpha> {
    let items: [T]

    func run(into sink: Sink, reverse: ReverseSink) {
        for item in items {
            sink.emit(item)
            reverse.emit(item)
        }
    }
}

func emitBoth<T: Alpha & Beta>(_ item: T, into sink: Sink, reverse: ReverseSink) {
    sink.emit(item)
    reverse.emit(item)
}

func emitSplitWhere<T: Alpha>(_ item: T, into sink: Sink, reverse: ReverseSink) where T: Beta {
    sink.emit(item)
    reverse.emit(item)
}

public func runCompositionOverloadGeneric() {
    let sink = Sink()
    let rev = ReverseSink()
    Forwarder(items: [AlphaItem(name: "x")]).run(into: sink, reverse: rev)
    Forwarder(items: [BothItem(name: "y", code: 2)]).run(into: sink, reverse: rev)
    emitBoth(BothItem(name: "z", code: 3), into: sink, reverse: rev)
    emitSplitWhere(BothItem(name: "w", code: 4), into: sink, reverse: rev)
    print(sink.log.joined(separator: ","))
    print(rev.log.joined(separator: ","))
}
