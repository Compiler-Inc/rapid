import Foundation

struct Settings: Kept {
    var isOn = false
    var size = 2
}

func kept() -> (Int, [String]) {
    var store: [String: Data] = [:]
    var settings = Settings.read(store)
    settings.size += 7
    settings.write(&store)
    return (Settings.read(store).size, store.keys.sorted())
}

func text<T: RawRepresentable>(of value: T) -> T.RawValue { value.rawValue }
