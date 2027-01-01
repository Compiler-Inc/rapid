import Combine

struct Oops: Error {}

func total(_ values: [Int]) -> Int {
    var result = 0
    _ = values.publisher.reduce(0, { $0 + $1 }).sink { result = $0 }
    return result
}

func failing(_ value: Int) -> AnyPublisher<Int, any Error> {
    if value < 0 { return Fail<Int, any Error>(error: Oops()).eraseToAnyPublisher() }
    return Just(value).setFailureType(to: (any Error).self).eraseToAnyPublisher()
}

func latest(_ values: [Int]) -> [String] {
    var seen: [String] = []
    let outer = PassthroughSubject<AnyPublisher<String, Never>, Never>()
    let watch = outer.switchToLatest().sink { seen.append($0) }
    for value in values { outer.send([value, value * 10].publisher.map { "\($0)" }.eraseToAnyPublisher()) }
    watch.cancel()
    return seen
}

struct Reading { var level: Double }

func levels(_ values: [Double]) -> [Double] {
    var seen: [Double] = []
    let readings = PassthroughSubject<Reading, Never>()
    let watch = readings.map(\.level).removeDuplicates().sink { seen.append($0) }
    for value in values { readings.send(Reading(level: value)) }
    watch.cancel()
    return seen
}
