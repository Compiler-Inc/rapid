struct SampleReport {
    private(set) var samples: [Sample] = []
    private(set) var skipped = 0
    private var factor: Float = 1

    lazy var peak: Float = samples.map { $0.value }.max() ?? 0

    init(_ commands: [Command]) {
        for command in commands {
            apply(command)
        }
    }

    private mutating func apply(_ command: Command) {
        switch command {
        case .sample(var sample):
            sample.value *= factor
            samples.append(sample)
        case .scale(let next):
            factor = next
        case .skip:
            skipped += 1
        }
    }

    var range: (low: Float, high: Float)? {
        guard let first = samples.first else { return nil }
        return samples.reduce((low: first.value, high: first.value)) { result, sample in
            (low: min(result.low, sample.value), high: max(result.high, sample.value))
        }
    }

    func count(_ quality: Quality?) -> Int {
        return samples.filter { $0.quality == quality }.count
    }
}

func text(_ sample: Sample) -> String {
    let quality = sample.quality.map { "\($0.rawValue)" } ?? "unrated"
    return "\(sample.time) \(sample.value) \(quality)"
}
