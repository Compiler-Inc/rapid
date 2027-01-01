import Foundation

struct Entry: Hashable {
    var phase: Phase
    var side: Side?
}

func name(_ phase: Phase) -> String {
    switch phase {
    case .waiting: return "waiting"
    case .running: return "running"
    case .done: return "done"
    @unknown default: return "phase \(phase.rawValue)"
    }
}

func enums() {
    let phases: [Phase] = [.waiting, .running, .last, phase_after(.done)]
    print(phases.map(name), phases.map(\.rawValue))
    print(phase_after(.waiting) == .running, Phase.done == .last, phases.contains(.done), phases.firstIndex(of: .running) ?? -1)
    print(Phase(rawValue: 0) == .running, Phase(rawValue: 55)?.rawValue ?? -9)
    print(Side(rawValue: 7) == .right, Side(rawValue: 8) == nil, Side.left.rawValue)
    var counts: [Phase: Int] = [:]
    for p in phases + [.done] { counts[p, default: 0] += 1 }
    print(counts[.done] ?? 0, counts[.waiting] ?? 0, counts.count)
    let both: Set<Side> = [.left, .right, .left]
    print(both.count, PlainTwo.rawValue, Plain(1) == PlainOne)
}

func masks() {
    var flags = flags_of(.left)
    print(flags.rawValue, flags == .all, flags.contains(.dry))
    flags.remove(.warm)
    flags.insert(Flags(rawValue: 2))
    print(flags.rawValue, flags.isEmpty, flags.union([.warm, .dry]).rawValue, Flags().rawValue, flags_of(.right) == [.dry])
}

func members() {
    let step = Step(side: .right)
    print(name(step.phase), step.side == .right, step.flags.isEmpty)
    step.phase = phase_after(step.phase)
    step.flags = [.warm, .dry]
    print(name(step.phase), step.flags == .all, step.side.rawValue)
    let a = Entry(phase: step.phase, side: step.side), b = Entry(phase: .running, side: .right)
    print(a == b, Set([a, b, Entry(phase: .done, side: nil)]).count)
}
