// `map` and `flatMap` of an optional function: they see a T?, so the function in it is converted on the way in.
final class Token {
    let name: String
    init(_ name: String) { self.name = name }
    deinit { print("end of \(name)") }
}

func once(_ make: (() -> Int)?) -> Int? { make.map { $0() } }

func twice(_ make: (() -> Int?)?) -> Int? { make.flatMap { $0() } }

func tell(_ sink: ((String) -> Void)?, _ text: String) -> Bool {
    let told: Bool? = sink.map { send in
        send(text)
        return true
    }
    return told ?? false
}

func held(_ make: (() -> Token)?) -> String { make.map { $0().name } ?? "nothing" }

func counted(from start: Int) -> (() -> Int)? {
    if start < 0 { return nil }
    var count = start
    return {
        count += 1
        return count
    }
}
