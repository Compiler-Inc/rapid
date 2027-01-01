final class Probe {
    var log: [String] = []

    func yes(_ name: String) -> Bool {
        log.append("\(name)+")
        return true
    }

    func no(_ name: String) -> Bool {
        log.append("\(name)-")
        return false
    }

    func number(_ value: Int) -> Int {
        log.append("n\(value)")
        return value
    }

    func missing(_ name: String) -> Int? {
        log.append("nil \(name)")
        return nil
    }

    func drain() -> String {
        var text = ""
        for entry in log {
            text += entry + " "
        }
        log = []
        return text
    }
}
