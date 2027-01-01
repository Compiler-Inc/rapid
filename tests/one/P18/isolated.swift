// The source of isolated.tt: closures that carry their actor.
class Box {}
func take(_ f: @escaping @isolated(any) () async -> Int) {}
func zero() -> Int { 0 }
func plain(_ n: Int, _ b: Box) { take { _ = b; return n } }
@globalActor actor A: GlobalActor { static let shared = A() }
func main(_ n: Int) { take { @A in n } }
