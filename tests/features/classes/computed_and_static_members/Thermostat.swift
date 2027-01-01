class Thermostat {
    static let lowest = -40
    static let label: String = "thermostat"
    static var range: Int { highest - lowest }
    static var highest: Int { 85 }
    class var kind: String { "plain" }

    var celsius: Double

    init(celsius: Double) {
        self.celsius = celsius
    }

    var fahrenheit: Double {
        get { celsius * 1.8 + 32 }
        set { celsius = (newValue - 32) / 1.8 }
    }

    var isFreezing: Bool { celsius <= 0 }

    static func clamp(_ value: Int) -> Int {
        if value < lowest { return lowest }
        if value > highest { return highest }
        return value
    }

    class func make(at degrees: Int) -> Thermostat {
        return Thermostat(celsius: Double(clamp(degrees)))
    }
}
