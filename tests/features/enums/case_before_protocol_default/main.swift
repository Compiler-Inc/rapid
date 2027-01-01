protocol Tagged {}
extension Tagged where Self: AdditiveArithmetic {
    static var neutral: Self { .zero }
}
enum State: Tagged {
    case neutral
    case ready
}
let initial: State = .neutral
print(initial == State.neutral)
