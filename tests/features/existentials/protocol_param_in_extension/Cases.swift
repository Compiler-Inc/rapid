protocol Sink {
    func emit(to other: Sink) -> String
}

extension Sink {
    func forwardExistential(_ value: any Sink) -> String {
        let run = { value.emit(to: value) }
        return run()
    }

    func forwardComposition(_ value: any Sink & CustomStringConvertible) -> String {
        let run = { value.emit(to: value) }
        return "\(run()):\(value.description)"
    }
}

struct ConsoleSink: Sink, CustomStringConvertible {
    var name: String
    var description: String { name }

    func emit(to other: Sink) -> String {
        return name
    }
}
