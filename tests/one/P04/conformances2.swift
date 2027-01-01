protocol A {}; protocol B: A {}; protocol C: A {}; protocol D: B, C {}; protocol Z {}
struct S1 {}
extension S1: D {}
extension S1: B {}
struct S2 {}
extension S2: B {}
extension S2: D {}
struct S3: C {}
extension S3: B {}
struct S4 {}
struct S5<T> {}
extension S5: B where T: A {}
extension S5: A where T: A {}
struct S6 {}
extension S6: C {}
protocol ZZ: Z {}; protocol ZY: Z {}
class K1: Z {}
class K4: K1, ZZ {}
protocol Y0 {}
class K5: Y0 {}
class K6: K5, ZZ {}
extension K5: Z {}
struct T5: ZY, ZZ {}
struct T6: ZY {}
extension T6: ZZ {}
struct T4: Z {}
@available(*, unavailable) extension T4: Equatable { static func == (a: T4, b: T4) -> Bool { true } }
enum N1: ~Copyable { case a, b }
enum F2: Z, Hashable { case a }
enum F3: Z, Equatable { case a }
enum F4 { case a }
extension F4: Hashable {}
enum F5 { case a }
extension F5: Equatable { static func == (a: F5, b: F5) -> Bool { true } }
extension F5: Z {}
enum F6: Int, Z, Equatable { case a }
enum F7: Int { case a }
extension F7: Z, RawRepresentable {}
enum F8 { case a }
extension F8: Comparable {}
