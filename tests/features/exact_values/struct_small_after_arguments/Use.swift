func label(_ n: Int, _ tag: Tag, _ name: String, _ other: Tag, _ scale: Double) -> String {
    if tag.shown && !other.shown {
        return "\(name) \(n) \(scale)"
    }
    return "hidden \(n)"
}
