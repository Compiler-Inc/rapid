struct Size {
    var width: Double
    var height: Int8
}

enum Mood {
    case calm
    case angry(Int)
}

final class Token {
    let id: Int
    init(id: Int) { self.id = id }
}

func mixedValues() -> [Any] {
    let filled: Int? = 64
    return [
        17, -2.5, "text", true, Size(width: 8.5, height: -7), Token(id: 900),
        Mood.angry(12), [1, 2, 3], filled as Any, (4, "four"), Int8(5),
    ]
}
