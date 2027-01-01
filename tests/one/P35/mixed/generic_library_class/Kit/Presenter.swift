open class Presenter<State: Equatable, Action, Event> {
    public private(set) var state: State
    public let events = Log<Event>()
    private var hidden = 3
    var count = 0

    public init(state: State) { self.state = state }

    private func secret() -> Int { hidden }
    open func take(_ action: Action) { count += 1 }
    open func failed(_ error: any Error) -> String { "failed \(error) \(secret())" }
    open var title: String { "plain" }
    public func perform(_ action: Action) -> Int { take(action); return count }
    public func set(_ new: State) { if new != state { state = new; changed(from: new) } }
    func changed(from old: State) { hidden += 1 }
    open class func name() -> String { "presenter" }
}

public final class Log<Event> {
    public private(set) var all: [Event] = []
    public init() {}
    public func send(_ event: Event) { all.append(event) }
}

open class Middle<Action>: Presenter<Int, Action, String> {
    open var limit = 5
    open override func take(_ action: Action) { super.take(action); set(state + 1) }
}
