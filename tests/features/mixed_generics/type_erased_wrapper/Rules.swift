struct LengthRule: Validator {
    let allowed: ClosedRange<Int>
    let name = "length"

    func problems(in input: String) -> [String] {
        return allowed.contains(input.count) ? [] : ["length \(input.count)"]
    }
}

struct FloorRule<Number: Comparable>: Validator {
    let floor: Number
    var name: String { return "floor \(floor)" }

    func problems(in input: Number) -> [String] {
        return input < floor ? ["\(input) below \(floor)"] : []
    }
}

struct Signup {
    var nickname: String
    var age: Int
    var deposit: Double
}

func signupRules() -> [AnyValidator<Signup>] {
    return [
        LengthRule(allowed: 2...8).pulledBack { $0.nickname },
        FloorRule(floor: 18).pulledBack { $0.age },
        FloorRule(floor: 2.5).pulledBack { $0.deposit },
    ]
}

func runRules<Input>(_ rules: [AnyValidator<Input>], on input: Input) -> [String] {
    return rules.flatMap { rule in
        rule.problems(in: input).map { rule.name + ": " + $0 }
    }
}
