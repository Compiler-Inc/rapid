actor Sensor: CustomStringConvertible {
    nonisolated let id: Int
    let place: String
    private var readings: [Double] = []

    init(id: Int, place: String) {
        self.id = id
        self.place = place
    }

    nonisolated var description: String {
        return "sensor \(id) in \(place)"
    }

    nonisolated func code(prefix: String) -> String {
        return prefix + "\(id * 11)"
    }

    nonisolated func recordTwice(_ value: Double) async -> Int {
        _ = await record(value)
        return await record(value * 2)
    }

    func record(_ value: Double) -> Int {
        readings.append(value)
        return readings.count
    }

    func highest() -> Double? {
        return readings.max()
    }
}
