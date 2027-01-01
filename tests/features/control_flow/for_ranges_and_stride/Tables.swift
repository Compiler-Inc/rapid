func triangle(_ rows: Int) -> [String] {
    var lines: [String] = []
    for row in 1...rows {
        var line = ""
        for column in 1...row {
            line += "\(row * column),"
        }
        lines.append(line)
    }
    return lines
}

func oddSquares(upTo limit: Int) -> Int {
    var sum = 0
    for n in 1...limit where n % 2 == 1 {
        sum += power(n, 2)
    }
    return sum
}

func samples(_ step: Double) -> [Double] {
    var out: [Double] = []
    for x in stride(from: -1.0, through: 1.0, by: step) {
        out.append(x * 4)
    }
    return out
}

func reversedText(_ n: Int) -> String {
    var text = ""
    for i in (0..<n).reversed() {
        text += "\(i)"
    }
    return text
}
