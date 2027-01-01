import Lib
class Mine: Base { var extra: String; init(extra: String) { self.extra = extra; super.init(n: 2) }
  override func run() -> String { "mine \(extra) " + super.run() }
  override var size: Int { super.size + 100 }
  func own() -> String { extra + "own" } }
final class More: Mine { let z = 5; override func own() -> String { super.own() + "\(z)" } }
func go() { let m = Mine(extra: "e"); print(drive(m), m.own()); m.n = 7
  let k = More(extra: "k"); print(drive(k), k.own(), k.z); let b: Base = k; print(b.run()) }
go()
