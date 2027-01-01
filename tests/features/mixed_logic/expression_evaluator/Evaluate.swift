func evaluate(_ expression: Expression, _ variables: [String: Int]) throws -> Int {
    switch expression {
    case .number(let value):
        return value
    case .variable(let name):
        guard let value = variables[name] else { throw MathError.unbound(name) }
        return value
    case .negate(let inner):
        return -(try evaluate(inner, variables))
    case .binary(let left, let sign, let right):
        let a = try evaluate(left, variables)
        let b = try evaluate(right, variables)
        switch sign {
        case "+": return a + b
        case "-": return a - b
        case "*": return a * b
        case "/" where b == 0: throw MathError.divisionByZero
        case "/": return a / b
        default: throw MathError.syntax("sign \(sign)")
        }
    }
}

func printed(_ expression: Expression) -> String {
    switch expression {
    case .number(let value): return "\(value)"
    case .variable(let name): return name
    case .negate(.number(let value)): return "-\(value)"
    case .negate(let inner): return "neg" + printed(inner)
    case let .binary(left, sign, right): return "(\(printed(left))\(sign)\(printed(right)))"
    }
}

func answer(_ source: String, _ variables: [String: Int]) -> String {
    do {
        let expression = try Parser.parse(source)
        let value = try evaluate(expression, variables)
        return printed(expression) + " = \(value)"
    } catch MathError.divisionByZero {
        return "division by zero"
    } catch {
        return "\(error)"
    }
}
