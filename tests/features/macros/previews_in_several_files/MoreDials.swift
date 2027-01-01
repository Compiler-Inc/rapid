import AppKit

#Preview {
    Dial(secondName + madeName()) { turns += 1 }
}

#Preview("Statements") {
    let dial = Dial(secondName) {}
    dial.isHidden = true
    return dial
}

private let secondName = ["second", "third"].joined(separator: ", ")
@MainActor var turns = 0
private func madeName() -> String { " made" }
