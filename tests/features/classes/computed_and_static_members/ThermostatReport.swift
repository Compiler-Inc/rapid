final class WallThermostat: Thermostat {
    override class var kind: String { "wall" }

    override class func make(at degrees: Int) -> Thermostat {
        return WallThermostat(celsius: Double(clamp(degrees)) + 0.5)
    }
}

func report(_ item: Thermostat) -> String {
    return "\(type(of: item).kind) \(item.celsius) \(item.fahrenheit) \(item.isFreezing)"
}

func warm(_ item: Thermostat, byFahrenheit delta: Double) {
    item.fahrenheit += delta
}

func limits() -> String {
    return "\(Thermostat.label) \(Thermostat.lowest) \(Thermostat.highest) \(Thermostat.range)"
}
