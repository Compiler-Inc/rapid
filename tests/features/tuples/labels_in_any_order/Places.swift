struct Window {
    var width = 0, height = 0
    var title: String? = nil
    var origin = (x: 0, y: 0)

    mutating func resize(to size: (height: Int, width: Int)) {
        (width: width, height: height) = size
    }
    mutating func flip() {
        (width: width, height: height) = (height: width, width: height)
    }
    mutating func rename(_ parts: (count: Int, name: String)) {
        (name: title, count: width) = parts
    }
}

final class Log {
    var lines: [String] = []
    subscript(_ name: String) -> Int {
        get { lines.append("get \(name)"); return 0 }
        set { lines.append("set \(name) \(newValue)") }
    }
}

func tell(_ log: Log, _ name: String, _ value: Int) -> Int {
    log.lines.append("value \(name)")
    return value
}

func order(_ log: Log) {
    (a: log["a"], b: log["b"]) = (b: tell(log, "b", 2), a: tell(log, "a", 1))
}

func partly(_ value: (a: Int, Int, c: Int)) -> [Int] {
    var x = 0, y = 0, z = 0
    (c: x, y, a: z) = value
    return [x, y, z]
}

func nested(_ value: (Int, (b: String, a: Int))) -> String {
    var number = 0, text = "", first = 0
    (first, (a: number, b: text)) = value
    return "\(first) \(number) \(text)"
}
