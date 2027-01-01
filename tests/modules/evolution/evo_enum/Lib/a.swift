public enum State { case idle; case busy(Int); case named(String, Int) }
@frozen public enum Two { case a, b(Int) }
public func current(_ i: Int) -> State { i == 0 ? .idle : i == 1 ? .busy(4) : .named("n", 2) }
