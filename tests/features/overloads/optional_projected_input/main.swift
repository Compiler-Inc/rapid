protocol Schedule { associatedtype Step }
struct LocalPlan: Schedule { typealias Step = Value }
struct Value { static let initial = Value() }

extension Schedule where Self == LocalPlan {
    static var local: LocalPlan { LocalPlan() }
}
func ready<S: Schedule>(_ step: S.Step?, schedule: S = .local) -> Bool {
    step != nil
}
print(ready(.initial))
print(ready(.initial, schedule: .local))
print(ready(.none, schedule: .local))
print(ready(.some(.initial), schedule: .local))
