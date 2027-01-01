public struct Tag { public var text: String; public var n: Int }

public final class Card {
    public var tag: Tag
    public init(tag: Tag) { self.tag = tag }
}
