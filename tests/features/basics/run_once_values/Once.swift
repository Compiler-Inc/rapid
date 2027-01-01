nonisolated(unsafe) var made = 0

let started: Int = note(3)
let title = "sh" + "elf with a long name"
nonisolated(unsafe) var free: Int = note(7)

func note(_ value: Int) -> Int {
    made += 1
    return value
}

func startedPlus(_ n: Int) -> Int { return started + n }
func shelfTitle() -> String { return title }
func take(_ n: Int) -> Int {
    free -= n
    return free
}
