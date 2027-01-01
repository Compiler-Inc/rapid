public enum State { case failed(Double); case idle; case waiting; case named(String, Int); case busy(Int) }
@frozen public enum Two { case a, b(Int) }
public func current(_ i: Int) -> State { i == 0 ? .idle : i == 1 ? .busy(4) : i == 2 ? .named("n", 2) : .failed(1) }
