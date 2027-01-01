public enum State { case idle, busy }
public func current(_ i: Int) -> State { i == 0 ? .idle : .busy }
public func text(_ s: State) -> String { switch s { case .idle: return "idle"; case .busy: return "busy" } }
