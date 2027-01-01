public struct Lists {
    public var words: [String]
    public var count: Int
    public var title: String?
    public init(words: [String], count: Int, title: String?) {
        self.words = words
        self.count = count
        self.title = title
    }
}
