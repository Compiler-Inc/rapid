class Part {
    let made: String
    init() { made = "plain" }
    init(from place: String) { made = "from " + place }
    func about() -> String { made }
}

class Wheel: Part, Decodable {
    var size: Int
    var name: String?
}

class Tyre: Wheel {
    var worn = false
    override func about() -> String { "\(super.about()) \(size) \(worn)" }
}

final class Lamp: Part, Codable {
    var watts = 5
}
