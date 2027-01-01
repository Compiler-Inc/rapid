import Foundation
class Plain {}; class NS: NSObject {}; @objc(Renamed) class Rn: NSObject {}; enum Sp { class In {} }
class Ge<T>: NSObject {}; class Gd: Ge<Int> {}
private class Pr: NSObject {}
func runNsclass() {
  print(NSStringFromClass(Plain.self), NSStringFromClass(NS.self), NSStringFromClass(Rn.self), NSStringFromClass(Sp.In.self), NSStringFromClass(Gd.self))
  for n in ["M.Plain", "M.NS", "Renamed", "M.Rn", "_TtCO1M2Sp2In", "M.Sp.In", "M.Gd", "_TtC1M2NS", "M.Nope"] { print(n, NSClassFromString(n).map { String(reflecting: $0) } ?? "nil") }
  print(NSStringFromClass(Pr.self), NSClassFromString(NSStringFromClass(Pr.self)) == Pr.self, NSStringFromClass(Ge<String>.self))
  if let c = NSClassFromString("M.NS") as? NSObject.Type { print(type(of: c.init())) }
}
