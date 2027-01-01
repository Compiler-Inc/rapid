public func total<F: Algebra>(_ values: [F]) -> Int {
    var sum = F.zero.parts.count + F.Part.zero.size
    for value in values { for part in value.parts { sum += part.size } }
    return sum
}

public func square<F: Algebra>(_ value: F) -> F { value.scaled(by: value) }

public func largest<S: Space>(_ value: S, _ factors: [S.Field]) -> Int {
    factors.flatMap { $0.parts }.map { $0.size }.max() ?? -1
}
