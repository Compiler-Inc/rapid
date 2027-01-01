@dynamicMemberLookup struct Two {
    struct Numbers { var x = 1 }
    struct Texts { var x = "s"; var y = 2 }
    var numbers = Numbers(), texts = Texts()
    subscript<T>(dynamicMember path: WritableKeyPath<Numbers, T>) -> T {
        get { numbers[keyPath: path] }
        set { numbers[keyPath: path] = newValue }
    }
    @_disfavoredOverload subscript<T>(dynamicMember path: WritableKeyPath<Texts, T>) -> T {
        get { texts[keyPath: path] }
        set { texts[keyPath: path] = newValue }
    }
    var all: String { "\(numbers.x) \(texts.x) \(texts.y)" }
}
func word() -> String { "w" }
func settled() -> String { var t = Two(); t.x = word(); t.x = 5; t.y = 8; return t.all }
func literal() -> String { var t = Two(); t.x = "t"; return t.all }
func chained(_ given: Two?) -> String { var t = given; t?.x = word() + "!"; t?.x = 7; return t?.all ?? "none" }
