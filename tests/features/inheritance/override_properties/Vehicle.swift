class Vehicle {
    var speed: Int = 30
    var wheels: Int { 4 }
    var title: String { "vehicle" }
    var load: Double {
        get { stored }
        set { stored = newValue }
    }
    private var stored: Double = 1.5

    var summary: String {
        return "\(title) \(wheels) \(speed) \(load)"
    }
}
