func sumOfCleanRows(_ grid: Grid) -> Int {
    var sum = 0
    outer: for row in grid.cells {
        var partial = 0
        for cell in row {
            if cell < 0 { continue outer }
            if cell == 99 { break outer }
            partial += cell
        }
        sum += partial
    }
    return sum
}

func run(_ commands: [String]) -> [String] {
    var log: [String] = []
    var index = 0
    loop: while index < commands.count {
        let command = commands[index]
        index += 1
        switch command {
        case "skip":
            index += 1
            continue loop
        case "stop":
            break loop
        case "nothing":
            break
        default:
            log.append(command)
        }
        log.append("after \(index)")
    }
    log.append("end \(index)")
    return log
}

func checked(_ value: Int) -> String {
    var note = "start"
    check: do {
        if value < 10 { break check }
        note += " big"
        if value % 2 == 1 { break check }
        note += " even"
    }
    return note + " done"
}
