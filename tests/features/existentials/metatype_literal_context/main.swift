protocol Stage {
    static var rank: Int { get }
}

struct Start: Stage { static let rank = 1 }
struct Work: Stage { static let rank = 2 }
struct Finish: Stage { static let rank = 3 }

func stages(_ complete: Bool) -> Int {
    let pipeline: [Stage.Type] = [
        Start.self,
        Work.self,
        { if complete { Finish.self } else { nil } }(),
    ].compactMap { $0 }
    return pipeline.reduce(0) { $0 * 10 + $1.rank }
}

print(stages(false), stages(true))
let reversed: [Stage.Type] = [Finish.self, nil, Start.self].compactMap({ step in return step })
print(reversed.map { $0.rank })
