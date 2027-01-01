import LegacyKit

public struct Actions {
    public var reply: ((String) -> Void)?

    public init(reply: ((String) -> Void)?) {
        self.reply = reply
    }
}

public enum Draft {
    public static func clean(_ text: String) -> String? {
        guard !text.isEmpty else { return nil }
        return text
    }
}

@MainActor
public final class Sink {
    public var items: [String] = []
    public init() {}
}

@MainActor
public func makePanel(actions: Actions) -> Panel {
    let reply = actions.reply
    return Panel(
        onReply: reply.map { send in
            { text in
                if let cleaned = Draft.clean(text) {
                    send(cleaned)
                }
            }
        }
    )
}

@MainActor
public func runCases() -> [String] {
    let sink = Sink()
    let p1 = makePanel(actions: Actions(reply: { sink.items.append($0) }))
    p1.trigger("")
    p1.trigger("hello")
    let p2 = makePanel(actions: Actions(reply: nil))
    p2.trigger("ignored")
    return sink.items
}
