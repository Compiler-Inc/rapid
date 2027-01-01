public struct Panel {
    public let onReply: (@MainActor (String) -> Void)?

    public init(onReply: (@MainActor (String) -> Void)? = nil) {
        self.onReply = onReply
    }

    @MainActor
    public func trigger(_ text: String) {
        onReply?(text)
    }
}
