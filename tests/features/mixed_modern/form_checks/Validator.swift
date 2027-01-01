@resultBuilder
enum CheckBuilder {
    static func buildExpression(_ check: Check) -> [Check] { [check] }
    static func buildBlock(_ parts: [Check]...) -> [Check] { parts.flatMap { $0 } }
    static func buildOptional(_ part: [Check]?) -> [Check] { part ?? [] }
    static func buildArray(_ parts: [[Check]]) -> [Check] { parts.flatMap { $0 } }
}

@dynamicMemberLookup
struct Reviewed {
    let form: Form
    let problems: [String]

    subscript<Value>(dynamicMember path: KeyPath<Form, Value>) -> Value {
        return form[keyPath: path]
    }
}

struct Validator {
    private let checks: [Check]

    init(@CheckBuilder _ checks: () -> [Check]) {
        self.checks = checks()
    }

    func callAsFunction(_ form: Form) -> Reviewed {
        let problems = checks.filter { !$0.passes(form) }.map(\.label)
        return Reviewed(form: form, problems: problems)
    }
}

func signUp(strict: Bool, ages: [Int]) -> Validator {
    return Validator {
        longer(\.name, than: 2, "name too short")
        for age in ages {
            Check(label: "not over \(age)") { $0.age > age }
        }
        if strict {
            present(\.email, "email missing")
            holds(\.agreed, "not agreed")
        }
    }
}
