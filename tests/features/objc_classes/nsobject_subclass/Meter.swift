import Foundation

class Meter: NSObject {
    let serial: Int
    var label: String
    private(set) var reading: Double
    var step: Int8 = 3

    init(serial: Int, label: String, reading: Double) {
        self.serial = serial
        self.label = label
        self.reading = reading
        super.init()
    }

    override convenience init() {
        self.init(serial: -1, label: "blank", reading: 0.5)
    }

    func advance() {
        reading += Double(step)
    }

    func report() -> String {
        return "\(serial) \(label) \(reading)"
    }

    deinit {
        print("meter \(serial) gone")
    }
}
