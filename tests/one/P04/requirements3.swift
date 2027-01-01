public protocol PA { func a() }
public protocol PB: PA { func b() }
public protocol PC: PA { func c() }
public protocol W1 { associatedtype T; associatedtype U: PA; associatedtype B: PB; associatedtype AA: PA }
public protocol W2: W1 where T: PA, U: PB { associatedtype C: PA where C == T; associatedtype D: W1 where D.T: PB }
public protocol W3: PA where Self: PB { func w() }
public protocol W4 where Self: PC { func w() }
public protocol W5: PB, PA {}
public protocol W6: PA, PB, PC {}
public protocol W7: Equatable, Comparable {}
public protocol SC: KC { func q() }
public protocol PAct { associatedtype F: Error; func th() throws(F); func dflt() }
public protocol Mk { func one(); func two(x: Int); func two(y: Int); func two(x: String) }
public protocol GenOnly { associatedtype E: PA; associatedtype E2 where E2 == E }
public class KC {}
