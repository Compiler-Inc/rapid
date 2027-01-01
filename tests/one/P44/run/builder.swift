// The stock side of a view builder. ROW: the result has a parameter pack of its own.
public protocol Piece { associatedtype Body: Piece; var body: Body { get } }
extension Never: Piece { public var body: Never { fatalError() } }
public struct Text: Piece {
    var text: String
    @inline(never) public init(text: String) { self.text = text }
    public var body: Never { fatalError() }
}
#if ROW
public struct Row<each T>: Piece {
    var count: Int
    @inline(never) init(_ value: repeat each T) { count = 0; for _ in repeat each value { count += 1 } }
    public var body: Never { fatalError() }
}
@resultBuilder public enum Pieces {
    @inline(never) public static func buildBlock<each C: Piece>(_ c: repeat each C) -> Row<repeat each C> {
        note("build", repeat each c)
        return Row(repeat each c)
    }
}
#else
public struct Row<T>: Piece {
    var value: T
    @inline(never) public init(_ value: T) { self.value = value }
    public var body: Never { fatalError() }
}
@resultBuilder public enum Pieces {
    @inline(never) public static func buildBlock<each C: Piece>(_ c: repeat each C) -> Row<(repeat each C)> {
        note("build", repeat each c)
        return Row((repeat each c))
    }
}
#endif
public struct Page { var title: String }

/* `some Piece` comes back in memory, as an R does. */
@_silgen_name("$s1M4PageV4bodyQrvg") func body_<R>(_ page: Page) -> R

@main enum Program {
    static func main() {
        let title = String(repeating: "title ", count: 5), page = Page(title: title)
        let line = "build" + String(repeating: " Text:Text(text: \"\(title)\")", count: N)
        for _ in 0..<3 {
            let row: Built = body_(page)
            #if ROW
            precondition(row.count == N)
            #else
            for child in Mirror(reflecting: row.value).children { precondition((child.value as! Text).text == title) }
            precondition(Mirror(reflecting: row.value).children.count == N)
            #endif
            expect("body", line)
        }
        print("P44 builder with \(N) children: passed")
    }
}
