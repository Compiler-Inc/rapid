protocol A {}; protocol B: A {}; protocol C: A {}; protocol D: B, C {}; protocol Z {}; protocol E0 { associatedtype X }
struct S1: D {}
struct S2: Z, D, A {}
struct S3: C, B {}
struct S4 {}
extension S4: Z {}
extension S4: B {}
extension S4: C {}
struct S5: A, Hashable { var x = 1 }
enum E1 { case a, b }
enum E2: String { case a, b }
enum E4: Z { case a(Int) }
enum E5: Equatable { case a(Int) }
enum E6: Error { case a(Int) }
enum E7: Comparable { case a, b }

struct S8<T>: Z {}
extension S8: A where T: A {}
extension S8: B where T: B {}
extension S8: Equatable where T: Equatable {}
extension S8: Hashable where T: Hashable {}
class K1: Z {}
class K2: K1, A {}
class K3: Error {}
extension S1: Z {}
typealias AZ = A & Z
struct T1: AZ {}
struct T2: AZ, B {}
struct T3 { struct In: A {}; enum Ie { case a } }
extension T3.In: Z {}
struct T4: @unchecked Sendable, @preconcurrency Z {}
enum E8: Character { case a = "a" }
enum Ea {}
