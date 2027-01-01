indirect enum Expression {
    case number(Int)
    case variable(String)
    case binary(Expression, Character, Expression)
    case negate(Expression)
}

enum MathError: Error {
    case syntax(String)
    case divisionByZero
    case unbound(String)
}

struct Parser {
    private var rest: Substring

    init(_ source: String) {
        rest = Substring(source.filter { $0 != " " })
    }

    static func parse(_ source: String) throws -> Expression {
        var parser = Parser(source)
        let result = try parser.sum()
        guard parser.rest.isEmpty else { throw MathError.syntax("extra \(parser.rest)") }
        return result
    }

    private mutating func sum() throws -> Expression {
        var left = try product()
        while let sign = rest.first, sign == "+" || sign == "-" {
            rest.removeFirst()
            left = .binary(left, sign, try product())
        }
        return left
    }

    private mutating func product() throws -> Expression {
        var left = try atom()
        while let sign = rest.first, sign == "*" || sign == "/" {
            rest.removeFirst()
            left = .binary(left, sign, try atom())
        }
        return left
    }

    private mutating func atom() throws -> Expression {
        guard let first = rest.first else { throw MathError.syntax("unexpected end") }
        if first == "-" {
            rest.removeFirst()
            return .negate(try atom())
        }
        if first == "(" {
            rest.removeFirst()
            let inner = try sum()
            guard rest.first == ")" else { throw MathError.syntax("missing )") }
            rest.removeFirst()
            return inner
        }
        let word = rest.prefix { $0.isLetter || $0.isNumber }
        guard !word.isEmpty else { throw MathError.syntax("unexpected \(first)") }
        rest = rest.dropFirst(word.count)
        if let value = Int(word) { return .number(value) }
        return .variable(String(word))
    }
}
