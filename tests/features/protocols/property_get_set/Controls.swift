protocol Adjustable {
    var label: String { get }
    var level: Int { get set }
}

struct Dial: Adjustable {
    let label: String
    var level: Int
    var enabled: Bool = true
}

struct Heater: Adjustable {
    var watts: Double
    var room: String

    var label: String {
        return "heater in \(room)"
    }

    var level: Int {
        get { return Int(watts / 100) }
        set { watts = Double(newValue) * 100 }
    }
}
