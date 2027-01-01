nonisolated(unsafe) var made = 0

let started: Int = note(3)
let title = "sh" + "elf with a long name"

enum Shelf {
    static let depth: Int = note(40)
    static let width: Int = depth + note(2)
    nonisolated(unsafe) static var free = note(7)
}

func note(_ value: Int) -> Int {
    made += 1
    return value
}

func widthTwice() -> Int { return Shelf.width + Shelf.width }
func startedPlus(_ n: Int) -> Int { return started + n }
func shelfTitle() -> String { return title }
func take(_ n: Int) -> Int {
    Shelf.free -= n
    return Shelf.free
}
