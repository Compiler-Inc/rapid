enum Action: Codable, Equatable {
    case move(x: Double, y: Double)
    case rename(String, Int8)
    case resize(to: Size, animated: Bool)
    case note(text: String?)
    case reset

    struct Size: Codable, Equatable {
        var width: Int
        var height: Int
    }
}

struct Step: Codable, Equatable {
    var order: Int
    var action: Action
}
