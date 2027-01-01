func outline(_ words: [String], indent: String) -> [String] {
    var lines: [String] = []
    var depth = 0

    func emit(_ text: String) {
        var line = ""
        for _ in 0..<depth {
            line += indent
        }
        lines.append(line + text)
    }

    func nest(_ body: () -> Void) {
        depth += 1
        body()
        depth -= 1
    }

    for word in words {
        emit(word)
        nest {
            emit("\(word.count)")
            nest { emit("end of \(word)") }
        }
    }
    return lines
}

func stepper(start: Int) -> () -> String {
    var value = start
    func advance() -> String {
        value *= -3
        let result = countPaths(rows: 2, columns: 2, blocked: [])
        return "\(value) \(result.paths)"
    }
    return advance
}
