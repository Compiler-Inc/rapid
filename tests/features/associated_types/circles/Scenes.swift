protocol Scene {
    associatedtype Content: Scene
    var content: Content { get }
    func draw(_ depth: Int) -> String
}
extension Scene {
    func draw(_ depth: Int) -> String { content.draw(depth + 1) }
}
/// The end of every chain is a type that is named by a protocol which refines Scene.
extension Never: Scene {
    var content: Never { fatalError() }
    func draw(_ depth: Int) -> String { "" }
}
protocol Leaf: Scene where Content == Never {
    var text: String { get }
}
extension Leaf {
    var content: Never { fatalError() }
    func draw(_ depth: Int) -> String { "\(depth)\(text)" }
}
struct Word: Leaf { var text: String }
struct Two<A: Scene, B: Scene>: Scene {
    var a: A, b: B
    var content: Never { fatalError() }
    func draw(_ depth: Int) -> String { a.draw(depth) + "," + b.draw(depth) }
}
struct Page: Scene {
    var title: String
    var content: Two<Word, Two<Word, Word>> { Two(a: Word(text: title), b: Two(a: Word(text: "x"), b: Word(text: "y"))) }
}
