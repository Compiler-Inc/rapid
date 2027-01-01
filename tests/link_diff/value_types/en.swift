public enum RS { case idle; case busy; case failed(Pair) }
public enum RQ { case a(x: Int, y: String); case b(Bool, Int); case c }
public enum RL { case s(String); case p(Pair); case l([Int]); case n }
