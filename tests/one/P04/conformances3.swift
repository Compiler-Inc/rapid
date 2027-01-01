protocol A {}; protocol B: A {}; protocol C: B {}; protocol D: A {}; protocol E: C, D {}
class K0: B {}; class K1: K0, C {}; class K2: K1 {}; class K3: K2, E {}
struct S0: E, A {}; struct S1 {}; extension S1: D {}; extension S1: C {}; extension S1: A {}
struct S2<T> {}; extension S2: C where T: C {}; extension S2: D where T: C {}; extension S2: A where T: A {}; extension S2: B where T: B {}
typealias AB = B & D; struct S3: AB {}; struct S4: C & D {}
enum N0: Int, A { case a }; enum N1: String, CustomStringConvertible { case a; var description: String { "" } }; enum N2 {}; enum N3: Hashable { case a(Int) }; enum N4 { case a; case b }; enum N5: Error { case a }; enum N6: A, Equatable { case a }
extension N4: B {}
struct S5: @unchecked Sendable, A {}; struct S6: ~Copyable, A2 {}; protocol A2: ~Copyable {}
struct O1 { struct I: E {} }; protocol P9: A {}
