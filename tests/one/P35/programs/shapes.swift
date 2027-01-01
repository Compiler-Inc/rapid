import Foundation
class E0 {}
class E1: E0 {}
class E2: NSObject {}
class Al: NSObject { var a: Int8 = 0; var b: Int8 = 0 }
class Am: Al { var c: Int8 = 0; var d: Int64 = 0; var e: Bool = false }
class An: Am { var f: Int16 = 0 }
class So { var a: Int8 = 0 }
class Sp: So { var b: Int32 = 0; @objc func f() {} }
class Sq: Sp { var c: Int8 = 0; @objc override func f() {} }
struct Em {}
class Ze: NSObject { var a: Int8 = 0; var e: Em = Em(); var b: Int8 = 0 }
class Zf: NSObject { var e: Em = Em() }
@objc protocol P1 {}
@objc protocol P2 {}
@objc protocol P3: P2 {}
protocol S1 { func q() }
class Pr: NSObject, P2, P1, S1 { func q() {} }
class Ps: Pr, P3 {}
class Pt: NSObject, P3, P2 {}
class Pu: NSObject, S1, P3, P1 { func q() {} }
extension E2: P1, P2 {}
final class Fi: NSObject { @objc func a() {}; @objc static func b() {}; var x: NSObject? = nil }
fileprivate class Fp: NSObject { @objc func a() {} }
class Cv: NSObject { override convenience init() { self.init(x: 1) }; @objc init(x: Int) { super.init() } }
class Un: NSObject { @objc init?(x: Int) { return nil }; @available(*, unavailable) override init() { fatalError() } }
actor Ac { var a: NSObject = NSObject(); var b: Int8 = 0 }
final class Dd: Hashable { var i: Int = 0; static func == (a: Dd, b: Dd) -> Bool { true }; func hash(into h: inout Hasher) {} }
func keep() -> AnyObject { Fp() }
