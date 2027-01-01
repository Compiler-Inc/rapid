class Vehicle: Codable {
    let wheels: Int
    var name: String

    init(wheels: Int, name: String) {
        self.wheels = wheels
        self.name = name
    }

    func summary() -> String {
        return "\(name) \(wheels)"
    }
}
