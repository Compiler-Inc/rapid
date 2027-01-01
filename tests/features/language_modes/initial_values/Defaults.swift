@MainActor func startOnMain() -> Int { 40 }

@MainActor
struct Settings {
    var volume = startOnMain()
    var name = "x"
}

@MainActor
final class Player {
    var volume = 4
    let kind = "player"
}

@MainActor
final class Loud {
    var volume = startOnMain()
}

func name<T>(_ value: T) -> String {
    "\(T.self)"
}

@MainActor
func initNames() -> [String] {
    [name(Player.init), name(Loud.init)]
}

@MainActor
func sum() -> Int {
    Settings().volume + Settings(volume: 1).volume + Player().volume + Loud().volume
}
