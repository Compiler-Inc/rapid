protocol P22 { static var k: Int { get } }; struct S22: P22 { static let k = 1 }; class C22: P22 { class var k: Int { 2 } }; final class D22: C22 { override class var k: Int { 3 } }
func k22(_ t: Any.Type) -> Int { (t as? any P22.Type)?.k ?? 0 }
func cls22(_ t: Any.Type) -> Bool { t is AnyClass }
func runCastsMeta() { print(k22(S22.self), k22(C22.self), k22(D22.self), k22(Int.self), cls22(S22.self), cls22(D22.self)); let t: Any.Type = D22.self; print((t as? C22.Type)!.k, t as? D22.Type == D22.self, t is S22.Type, (t as Any) as? C22.Type != nil)
  let c: C22.Type = D22.self; print(c as? D22.Type == nil, (c as! D22.Type).k) }
