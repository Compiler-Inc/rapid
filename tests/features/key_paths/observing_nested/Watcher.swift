import Foundation

func watch(_ tank: Tank) -> [NSKeyValueObservation] {
    let main = tank.observe(\.valve.turns, options: .new) { tank, _ in print("valve", tank.valve.turns) }
    let spare = tank.observe(\.overflow?.turns, options: .new) { tank, _ in print("overflow", tank.overflow?.turns ?? 0) }
    return [main, spare]
}
