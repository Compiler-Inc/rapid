protocol Piece { associatedtype Body: Piece; var body: Body { get } }
extension Never: Piece { var body: Never { fatalError() } }
struct Text: Piece { var text: String; var body: Never { fatalError() } }
struct Both<A: Piece, B: Piece>: Piece { var a: A; var b: B; var body: Never { fatalError() } }
@resultBuilder enum Pieces {
    static func buildBlock<A: Piece, B: Piece>(_ a: A, _ b: B) -> Both<A, B> { return Both(a: a, b: b) }
}
struct Page: Piece {
    var title: String
    @Pieces var body: some Piece {
        Text(text: title)
        Text(text: "end")
    }
}
