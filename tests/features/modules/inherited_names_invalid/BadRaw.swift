typealias Label = String
enum Duplicate: Label {
    typealias Label = Int
    case repeated
    case other = "repeated"
}
