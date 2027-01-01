func listing(of sensors: [Sensor]) -> String {
    var text = ""
    for sensor in sensors {
        text += sensor.code(prefix: "s-") + " " + sensor.description + "; "
    }
    return text
}

func same(_ a: Sensor, _ b: Sensor) -> Bool {
    return a === b
}

func fill(_ sensor: Sensor, with values: [Double]) async -> Double {
    for value in values {
        _ = await sensor.recordTwice(value)
    }
    return await sensor.highest() ?? -99
}
