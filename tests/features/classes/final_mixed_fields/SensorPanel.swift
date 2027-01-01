func makeSensor(named name: String) -> Sensor {
    return Sensor(code: -12, name: name, channel: 40_000)
}

func line(for sensor: Sensor) -> String {
    let problem = sensor.lastError ?? "none"
    return "\(sensor.code) \(sensor.name) \(sensor.reading) \(sensor.enabled) \(problem) \(sensor.retries) \(sensor.channel)"
}

func calibrate(_ sensor: Sensor, offset: Double) {
    sensor.reading += offset
    sensor.retries = sensor.retries * 10
    sensor.name += "*"
    sensor.enabled.toggle()
}
