struct Sensor: Codable, Equatable {
    let id: Int
    var offset: Int8
    var name: String
    var active: Bool
    var level: Double
    var ticks: UInt32

    var scaled: Double { level * 2 }
}
