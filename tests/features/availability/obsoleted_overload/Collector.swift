import Foundation

@objc public enum ThemeStyle: Int {
    case automatic = 0
    case light
    case dark
}

public final class Client: NSObject, Sendable {
    public static let shared = Client(name: "default")
    public let name: String

    public init(name: String) {
        self.name = name
    }
}

public class Collector: NSObject {
    public let client: Client
    public let style: ThemeStyle

    @objc(`init`)
    @available(swift, deprecated: 0.0.1, obsoleted: 0.0.1, renamed: "init()")
    public convenience override init() {
        self.init(client: Client.shared)
    }

    @objc(initWithStyle:)
    @available(swift, deprecated: 0.0.1, obsoleted: 0.0.1, renamed: "init()")
    public convenience init(style: ThemeStyle) {
        self.init(style: style)
    }

    public init(client: Client = .shared, style: ThemeStyle = .automatic) {
        self.client = client
        self.style = style
    }
}

struct Formatter {
    @available(swift, obsoleted: 0.0.1)
    func render(value: Int) -> String {
        return render(value: value)
    }

    @available(*, unavailable)
    func pick(value: Int) -> String {
        return "gone"
    }

    @available(swift, introduced: 99)
    func future(value: Int) -> String {
        return "future"
    }

    func render(prefix: Int = 10, value: Int = 0) -> String {
        return "\(prefix):\(value)"
    }

    func pick(tag: String = "ok", value: Int = 0) -> String {
        return "\(tag):\(value)"
    }

    func future(tag: String = "now", value: Int = 0) -> String {
        return "\(tag):\(value)"
    }
}
