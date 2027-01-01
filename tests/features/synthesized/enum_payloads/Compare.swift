func countEqual(_ commands: [Command], to wanted: Command) -> Int {
    var count = 0
    for command in commands where command == wanted {
        count += 1
    }
    return count
}

func opposite(_ a: Direction, _ b: Direction) -> Bool {
    if a == .north { return b == .south }
    if a == .south { return b == .north }
    if a == .east { return b == .west }
    return b == .east
}

func withoutRepeats(_ commands: [Command]) -> [Command] {
    var seen: Set<Command> = []
    return commands.filter { seen.insert($0).inserted }
}
