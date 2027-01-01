protocol Stage<Input, Output> {
    associatedtype Input
    associatedtype Output
    func process(_ input: Input) -> Result<Output, StageError>
}

enum StageError: Error, Equatable {
    case rejected(String, code: Int)
    case empty
}

struct Chain<First: Stage, Second: Stage>: Stage where First.Output == Second.Input {
    let first: First
    let second: Second

    func process(_ input: First.Input) -> Result<Second.Output, StageError> {
        return first.process(input).flatMap { second.process($0) }
    }
}

struct Transform<Input, Output>: Stage {
    let body: (Input) -> Output

    func process(_ input: Input) -> Result<Output, StageError> {
        return .success(body(input))
    }
}

extension Stage {
    func then<Next: Stage>(_ next: Next) -> Chain<Self, Next> where Next.Input == Output {
        return Chain(first: self, second: next)
    }

    func map<Final>(_ body: @escaping (Output) -> Final) -> some Stage<Input, Final> {
        return then(Transform(body: body))
    }
}
