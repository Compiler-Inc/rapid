/* `.Words.close`: the first name behind the dot can be a type inside of the type that the place wants. */

extension String {
    enum Words {
        static var close: String { "Close" }
        static func count(_ n: Int, _ end: String = "!") -> String { "Count \(n)\(end)" }
    }
}

struct Label {
    let text: String = .Words.close
    var other: String? = .Words.count(2)
}

func close() -> String { return .Words.close }
func maybe() -> String? { .Words.close }
func show(_ text: String, _ other: String? = nil) { print(text, other ?? "-") }

struct Paint: Equatable {
    var name: String
    enum Dark {
        static let red = Paint(name: "dark red")
        enum Very { static func red(_ n: Int) -> Paint { Paint(name: "very \(n)") } }
    }
    struct Mix {
        var parts: Int
        static let usual = Mix(8)
        init(_ parts: Int) { self.parts = parts }
        var paint: Paint { Paint(name: "mix \(parts)") }
        func twice() -> Mix { Mix(parts * 2) }
        static func make(_ parts: Int) -> Mix { Mix(parts) }
        static subscript(_ n: Int) -> Paint { Paint(name: "at \(n)") }
    }
    typealias Night = Dark
    func darker() -> Paint { Paint(name: name + "+") }
}

struct Box<T> {
    var value: T
    enum Kinds { static func one(_ value: T) -> Box<T> { Box(value: value) } }
}

struct Other { enum Night { static let blue = Other() } }

func pick(_ paint: Paint) -> String { "paint" }
func pick(_ other: Other) -> String { "other" }
func value<T>(of box: Box<T>) -> T { box.value }

enum Step { case walk(Int), stop; enum Usual { static let first = Step.walk(1), last = Step.stop } }
func steps(_ n: Int) -> Step { switch n { case 0: .Usual.first; default: .Usual.last } }
