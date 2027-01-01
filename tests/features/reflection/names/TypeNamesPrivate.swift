private struct Pv33 { fileprivate enum Pe { case z }; let e = Pe.z }
fileprivate final class Pc33<T> { var t: T; init(_ t: T) { self.t = t } }
func local33() -> Any { struct Loc { var a = 1 }; return Loc() }
func runTypeNamesPrivate() -> [String] {
  var r = ["\(Pv33())", "\(type(of: Pc33(1)))", "\(Pv33.Pe.z)", String(reflecting: Pv33.self), String(reflecting: Pc33<Pv33>.self)]
  let l = local33(); r.append("\(l)"); r.append("\(type(of: l))"); r.append(String(reflecting: type(of: l)))
  var s = ""; dump(Pv33(), to: &s); r.append(s); return r }
