final class Sensor {
    let code: Int8
    var reading: Double
    var name: String
    var enabled: Bool
    var lastError: String?
    var retries: Int
    let channel: UInt16

    init(code: Int8, name: String, channel: UInt16) {
        self.code = code
        self.reading = -1.5
        self.name = name
        self.enabled = true
        self.lastError = nil
        self.retries = 3
        self.channel = channel
    }

    func record(_ value: Double) {
        reading = value
        retries += 1
    }

    func fail(_ message: String) {
        lastError = message
        enabled = false
    }
}
