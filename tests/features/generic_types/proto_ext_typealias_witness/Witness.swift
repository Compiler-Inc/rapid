protocol WitnessRep {
    associatedtype Value
}

protocol WitnessBase {
    associatedtype Rep: WitnessRep where Rep.Value == Self
}

struct WitnessStorage<V>: WitnessRep {
    typealias Value = V
}

extension WitnessBase where Self: RawRepresentable {
    typealias Rep = WitnessStorage<Self>
}

struct WitnessSample: WitnessBase, RawRepresentable {
    var rawValue: Int
    init?(rawValue: Int) { self.rawValue = rawValue }
}

func witnessRepType<T: WitnessBase>(_ value: T) -> T.Rep.Type {
    T.Rep.self
}

func runProtoExtWitness() -> String {
    let sample = WitnessSample(rawValue: 7)!
    let ty: WitnessStorage<WitnessSample>.Type = witnessRepType(sample)
    return "\(sample.rawValue) \(ty == WitnessStorage<WitnessSample>.self)"
}
