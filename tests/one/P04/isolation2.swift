nonisolated protocol Pa { func f() }
@MainActor struct A1: Pa { func f() {}; func other() {}; var x: Int { 1 } }
@MainActor enum En: String { case a }
nonisolated protocol P { func f() }
nonisolated protocol Q: P { func g() }
nonisolated protocol D { func f(); func g() }
nonisolated extension D { func g() {} }
nonisolated protocol D2 { func f() }
extension D2 { func f() {} }
@MainActor struct G3: Q { nonisolated func f() {}; func g() {} }
@MainActor struct G4: Q { func f() {}; nonisolated func g() {} }
@MainActor struct G6: D { func f() {} }
@MainActor struct G7: D2 {}
@MainActor enum B1 { case a, b }
@MainActor class B4: P { func f() {} }
@MainActor class B5: B4, D { func g() {} }
@MainActor struct B6 { struct In: P { func f() {} }; enum E { case a } }
