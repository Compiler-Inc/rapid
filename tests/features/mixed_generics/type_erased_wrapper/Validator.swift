protocol Validator<Input> {
    associatedtype Input
    var name: String { get }
    func problems(in input: Input) -> [String]
}

struct AnyValidator<Input>: Validator {
    let name: String
    private let check: (Input) -> [String]

    init<V: Validator>(_ base: V) where V.Input == Input {
        name = base.name
        check = { base.problems(in: $0) }
    }

    init(name: String, check: @escaping (Input) -> [String]) {
        self.name = name
        self.check = check
    }

    func problems(in input: Input) -> [String] {
        return check(input)
    }
}

extension Validator {
    func erased() -> AnyValidator<Input> {
        return AnyValidator(self)
    }

    func pulledBack<Outer>(_ get: @escaping (Outer) -> Input) -> AnyValidator<Outer> {
        return AnyValidator<Outer>(name: "outer " + name) { outer in
            self.problems(in: get(outer))
        }
    }
}
