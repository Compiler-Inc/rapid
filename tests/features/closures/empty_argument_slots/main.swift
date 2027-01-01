final class Payload<State> {
    let value: Int
    init(_ value: Int) { self.value = value }
}

func invoke<State>(_ state: State, _ body: @escaping (State, Payload<State>) -> Int) -> Int {
    body(state, Payload<State>(17))
}

final class Receiver {
    let offset: Int
    init(_ offset: Int) { self.offset = offset }
    func receive(_ state: (), _ payload: Payload<Void>) -> Int {
        offset + payload.value
    }
}

func combine<A, B>(_ a: A, _ b: B, _ body: @escaping (A, Int, B, Int) -> Int) -> Int {
    body(a, 4, b, 9)
}

func digits(_ first: (), _ tens: Int, _ second: (), _ ones: Int) -> Int {
    tens * 10 + ones
}

let receiver = Receiver(6)
print(invoke((), receiver.receive))
print(combine((), (), digits))
