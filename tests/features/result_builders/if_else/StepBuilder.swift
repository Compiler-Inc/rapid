struct Step {
    var name: String
    var minutes: Int
}

@resultBuilder
struct StepBuilder {
    static func buildExpression(_ step: Step) -> [Step] {
        return [step]
    }

    static func buildExpression(_ name: String) -> [Step] {
        return [Step(name: name, minutes: 5)]
    }

    static func buildBlock(_ parts: [Step]...) -> [Step] {
        return parts.flatMap { $0 }
    }

    static func buildEither(first part: [Step]) -> [Step] {
        return part
    }

    static func buildEither(second part: [Step]) -> [Step] {
        return part + [Step(name: "else", minutes: -1)]
    }
}
