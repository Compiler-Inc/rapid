import Marks

struct MissingName: OnlyInside {
    typealias OnlyInside = Tagged
    let value: Int
}
