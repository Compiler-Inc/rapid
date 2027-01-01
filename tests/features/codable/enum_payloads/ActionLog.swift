import Foundation

func stepsText(_ steps: [Step]) throws -> [String] {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    return try steps.map { String(decoding: try encoder.encode($0), as: UTF8.self) }
}

func step(from text: String) throws -> Step {
    return try JSONDecoder().decode(Step.self, from: Data(text.utf8))
}

func label(for action: Action) -> String {
    switch action {
    case .move(let x, let y):
        return "move \(x) \(y)"
    case .rename(let name, let suffix):
        return "rename \(name) \(suffix)"
    case .resize(let size, let animated):
        return "resize \(size.width) by \(size.height) \(animated)"
    case .note(let text):
        return "note \(text ?? "empty")"
    case .reset:
        return "reset"
    }
}
