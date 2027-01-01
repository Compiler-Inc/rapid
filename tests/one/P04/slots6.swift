struct Er: Error {}; struct Er2: Error {}
class T0 { func a() throws(Er) {}; func b() throws(Er) {}; func c() throws {}; func d() async -> Int { 1 }; func e(_ f: () throws(Er) -> Void) {}; func g() throws(Er) {}; func h(_ x: Int, _ f: @MainActor () -> Void) {}; var tv: Int { get throws(Er) { 1 } } }
class T1: T0 { override func a() {}; override func b() throws(Er) {}; override func c() throws(Er) {}; override func h(_ x: Int, _ f: @MainActor () -> Void) {}; override var tv: Int { get throws(Er) { 1 } } }
class T2: T1 { override func a() {}; override func c() {} }
protocol Pt {}; protocol Pc: AnyObject {}
class Kc: Pt, Pc {}; class Kd: Kc {}
class U0 { func a(_ x: any Pt) {}; func b(_ x: Kd) {}; func c() -> any Pt { Kc() }; func d() -> Any { 1 }; func e() -> Kc?? { nil }; func f() -> (Kc?, Kc) { (nil, Kc()) }; func g(_ x: Int?) {}; func h() -> any Pc { Kc() }; func i(_ x: [Kd]) {}; func j() -> AnyObject { Kc() }; func k() -> () -> Kc? { { nil } }; func l(_ x: (Kc) -> Kc?) {}; func m() -> any (Pt & Pc) { Kc() }; func n() -> Kc.Type { Kc.self }; func o() -> any Pt.Type { Kc.self }; func p() -> Void {} ; func q(_ x: Kd...) {}; func r(_ x: Kd, _ y: Kd?) {} }
class U1: U0 { override func b(_ x: Kc) {}; override func f() -> (Kd, Kd) { (Kd(), Kd()) }; override func k() -> () -> Kd { { Kd() } }; override func l(_ x: (Kd) -> Kc?) {}; override func p() {}; override func r(_ x: Kc?, _ y: Kc?) {} }
class U2: U1 { override func b(_ x: Kc?) {}; }
class W0 { func a(x: Int) {}; func a(y: Int) {}; func a(_ x: Int) {}; func a(_ x: String) {}; func a() {}; func a<T>(_ x: T) {}; static func a() {}; var b: Int { 1 }; class var b: Int { 1 }; func c(_ x: Int, _ y: Int = 2) {}; func c(_ x: Int) {} }
class W1: W0 { override func a(y: Int) {}; override func a(_ x: String) {}; override func a<T>(_ x: T) {}; override class var b: Int { 1 }; override func c(_ x: Int) {} }
class W2: W1 { override func a(_ x: Int) {}; override func a(x: Int) {}; override var b: Int { 1 }; override func c(_ x: Int, _ y: Int) {} }
actor Ac { var x = 1; let y = 2; func f() {}; nonisolated func n() {}; nonisolated var nv: Int { 1 }; private func p() {}; static func s() {}; init() {}; init(a: Int) {}; subscript(i: Int) -> Int { 1 }; final func ff() {}; isolated deinit {} }
actor Ad<T> { var t: T; init(t: T) { self.t = t }; func g(_ x: T) {} }
