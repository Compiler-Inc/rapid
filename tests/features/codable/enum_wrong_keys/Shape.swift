enum Shape: Codable {
    case dot
    case circle(radius: Double)
    case named(name: String, size: Int)
}
