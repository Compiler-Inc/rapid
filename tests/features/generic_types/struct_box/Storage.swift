struct Lamp {
    var watts: Double
    var room: String
    var on: Bool
}

func relight(_ box: inout Box<Lamp>, room: String) -> Lamp {
    return box.swap(for: Lamp(watts: box.content.watts * 2, room: room, on: !box.content.on))
}

func text(_ box: Box<Lamp>) -> String {
    return "\(box.code) \(box.content.watts) \(box.content.room) \(box.content.on) \(box.opened)"
}

func flippedCount(_ pair: Pair<Int8, String>) -> String {
    let other = pair.flipped
    return other.left + " \(other.right)"
}
