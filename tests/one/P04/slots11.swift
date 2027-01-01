import Foundation
class A: NSObject {}
class B: A {}
class C: A { override init() {} }
class D: C {}
class E: C { override init() {} }
class F: NSObject { override init() {} }
class G: F {}
class H: NSObject { init(x: Int) {} }
class I: H {}
class J: H { override init(x: Int) { super.init(x: x) } }
class K: NSObject { @nonobjc init(y: Int) { super.init() }; required override init() {} }
class L: K {}
class M { dynamic func a() {}; dynamic var w = 1; init() {} }
class N: M { override func a() {}; override var w: Int { get { 1 } set {} } }
class O: NSObject { @objc dynamic var w = 1; @objc dynamic func f() {} }
class P: O { override var w: Int { get { 1 } set {} }; override func f() {} }
class Q: O { override var w: Int { didSet {} } }
class R: NSObject { override var description: String { "" } }
class S: R { override var description: String { "s" } }
class T: O { override var w: Int { get { 1 } set {} } ; func own() {} }
class U: T { override var w: Int { get { 2 } set {} }; override func own() {} }
class V: O { override final var w: Int { get { 1 } set {} } }
class W: NSObject { override var description: String { get { "" } set {} } }
class X: W { override var description: String { get { "" } set {} } }
class Y: O { @objc dynamic var ro: Int { 1 } }
class Z: Y { override var ro: Int { get { 1 } set {} } }
class Z2: Z { override var ro: Int { get { 1 } set {} } }
