public enum State { case idle, busy(Int) }
public func current(_ i: Int) -> State { i == 0 ? .idle : .busy(4) }
