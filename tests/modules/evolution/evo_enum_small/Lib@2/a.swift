public enum State { case dead(String); case idle, busy(Int) }
public func current(_ i: Int) -> State { i == 0 ? .dead("x") : .busy(4) }
