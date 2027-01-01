protocol A { func f() throws; func g(_ x: Int); func h() async throws; var v: Int { get throws }; func k<T>(_ t: T) }
protocol B: A {}
extension A { func f() throws {}; func g(_ x: Int) {}; func h() async throws {}; var v: Int { get throws { 1 } }; func k<T>(_ t: T) {} }
extension B { func f() {}; func h() {}; var v: Int { 1 } }
struct S1: A { func f() {}; func h() {}; var v: Int { 2 }; func k(_ t: Int) {} }
struct S2: B { func h() async {} }
struct S3: B { func g<Q>(_ x: Q) {}; func g(_ x: Int...) {}; func g(_ x: Int, _ y: Int = 1) {} }
struct S4<T>: A { func g<Q: Equatable>(_ x: Q) {} }
extension S4 where T == Int { func f() throws {}; func g(_ x: Int) {} }
extension S4 { func f() {} }
class K1: B { func f() {}; func g(_ x: Int) {} }
class K2: K1 { override func f() {}; func h() {} }
class K3 { func f() {}; func g<Q>(_ x: Q) {} }
class K4: K3, A { func g(_ y: Int) {} ; func k<Z>(_ t: Z) {} }
class K5: K3, A {}
struct S5: A { @_disfavoredOverload func g(_ x: Int) {} ; func g<T: BinaryInteger>(_ x: T) {} }
struct S6: A { func f(_ x: Int = 1) {} }
protocol C1 { func m(); func n() }
protocol C2 { func m(); func n() }
extension C1 { func m() {}; func n() {} }
extension C2 where Self: C1 { func m() {} }
extension C1 where Self: C2 { func n() {} }
struct T1: C1, C2 { }
struct T2: C1 {}
protocol D1 { associatedtype E; func one() -> E; func two(_ e: E); func three(_ e: E?) }
extension D1 where E: Equatable { func two(_ e: E) {} }
extension D1 where E == String { func two(_ e: String) {} }
extension D1 { func two(_ e: E) {}; func three(_ e: E?) {} }
struct U1: D1 { func one() -> Int { 1 } }
struct U2: D1 { func one() -> String { "" } }
struct U3: D1 { struct Ne {}; func one() -> Ne { Ne() } }
struct U4<X>: D1 { func one() -> [X] { [] } }
extension U4 where X: Equatable { func three(_ e: [X]?) {} }
struct U5<X: Equatable>: D1 { func one() -> [X] { [] } }
enum V1: Equatable { case a(Int); static func == (a: V1, b: V1) -> Bool { true } }
extension V1 { static func != (a: V1, b: V1) -> Bool { true } }
func == (a: V1, b: V1) -> Bool { false }
struct V2 { var a = 1 }
extension V2: Equatable {}
func == (a: V2, b: V2) -> Bool { false }
struct V3<T> { var a: T }
func == <T>(a: V3<T>, b: V3<T>) -> Bool { false }
extension V3: Equatable where T: Equatable {}
extension V3: Hashable where T: Hashable { func hash(into h: inout Hasher) {}; var hashValue: Int { 1 } }
class V4: Equatable { static func == (a: V4, b: V4) -> Bool { true } }
class V5: V4, Comparable { static func < (a: V5, b: V5) -> Bool { true } }
