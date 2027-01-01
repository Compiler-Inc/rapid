struct Tint { let n: Int }
struct Face { let n: Int }

protocol Key { associatedtype Value; static var name: String { get } }

enum Scopes {
    struct One {
        let font: FontOne
        let mark: Mark
        enum FontOne: Key { typealias Value = Tint; static let name = "one" }
        enum Mark: Key { typealias Value = Int; static let name = "mark" }
    }
    struct Two {
        let font: FontTwo
        enum FontTwo: Key { typealias Value = Face; static let name = "two" }
    }
}
