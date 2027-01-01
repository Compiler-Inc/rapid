// Actors further down than eight protocols, and code that runs on no actor.
protocol P0: Actor { var n: Int { get set } }
protocol P1: P0 {}
protocol P2: P1 {}
protocol P3: P2 {}
protocol P4: P3 {}
protocol P5: P4 {}
protocol P6: P5 {}
protocol P7: P6 {}
protocol P8: P7 {}
protocol P9: P8 {}
protocol P10: P9 {}
protocol P11: P10 {}
extension P11 { func bump() -> Int { n += 1; return n } }
actor Deep: P11 { var n = 4 }

@globalActor actor Disk { static let shared = Disk() }
typealias OnDisk = Disk
@OnDisk var level = 3
@OnDisk func read() -> Int { level += 1; return level }
protocol Saver { @Disk func save() -> Int }
protocol Safe: Saver {}
struct File: Safe { func save() -> Int { read() } }
@Disk final class Cache: Safe { func save() -> Int { read() * 10 } }

func away(_ t: Table, _ s: Sub, _ f: Free) -> [Int] { [t.load("ab"), s.show("abc"), f.size(), f.name.count] }
