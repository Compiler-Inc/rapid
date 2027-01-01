// Closures in closures, other names for the actor, parentheses and function values, from source.
@MainActor func ui() {}
nonisolated func pure() {}
@concurrent nonisolated func work() async {}
nonisolated func use(_ c: Counter) {}
@concurrent nonisolated func useLater(_ c: Counter) async {}
nonisolated func plain(_ f: @escaping () async -> Void) {}
nonisolated func now(_ f: () -> Void) {}
nonisolated func sent(_ f: sending @escaping () async -> Void) {}
nonisolated func erased(_ f: @escaping @isolated(any) () async -> Void) {}
nonisolated func inherits(@_inheritActorContext _ f: sending @escaping @isolated(any) () async -> Void) {}
nonisolated func inheritsAnywhere(@_inheritActorContext _ f: @escaping @Sendable () async -> Void) {}
nonisolated func keeps(@_inheritActorContext(always) _ f: sending @escaping @isolated(any) () async -> Void) {}
nonisolated func keepsAnywhere(@_inheritActorContext(always) _ f: @escaping @Sendable () async -> Void) {}
nonisolated func take(_ f: @escaping (Counter) async -> Void) {}
nonisolated func auto(_ f: @autoclosure @escaping @isolated(any) () -> Int) {}
actor Counter {
    var n = 0
    let k = 1
    func a() { plain { keeps { await work() } } }
    func b() { plain { [weak self] in keeps { await work() } } }
    func c() { inherits { [self] in keeps { await work() } } }
    func d() { let f = { keeps { await work() } }; f() }
    func e() { inherits { now { keeps { await work() } }; _ = self.k } }
    func f() { plain { use(self); keeps { await work() } } }
    func g() { plain { [self] in use(self); keeps { await work() } } }
    func h() { keeps(({ await work() })) }
    func i() { sent(({ _ = await self.n })) }
    func j() { inheritsAnywhere(({ _ = await self.n })) }
    func other(_ o: Counter) { keeps { [self = o] in _ = await self.n } }
    func bound(_ o: Counter?) { if let self = o { keeps { _ = await self.n } } }
    func guarded(_ o: Counter?) {
        guard let self = o else { return }
        keeps { keepsAnywhere { await work() }; _ = await self.n }
        keepsAnywhere { keepsAnywhere { await work() }; _ = await self.n }
    }
}
func given(_ c: isolated Counter) {
    inherits { keeps { await work() } }
    take { x in plain { _ = c.n; await useLater(x) } }
    take { x in erased { await useLater(x); _ = c.n } }
}
@MainActor func value(_ f: (sending @escaping () async -> Void) -> Void) { f { await work() } }
@MainActor func m1() { sent(({ pure() })) }
@MainActor func m2() { sent(({ await ui() })) }
@MainActor func m3() { inheritsAnywhere(({ pure() })) }
enum Case { case a(() async -> Void); case b(@Sendable () async -> Void) }
@MainActor func cases() { _ = Case.a({ ui() }); _ = Case.b({ await ui() }) }
func autos() { auto(1) }
// `[self]` that names another self, and overrides of members on no actor.
extension Counter {
    func listedGuard(_ o: Counter?) {
        guard let self = o else { return }
        keeps { [self] in _ = await self.n }
        plain { [self] in _ = await self.n }
        inherits { [self] in _ = await self.n }
        inherits { [self = self] in keeps { await work() }; _ = await self.n }
    }
    func listedIf(_ o: Counter?) { if let self = o { plain { [self] in use(self) } } }
}
func listedOther(_ c: isolated Counter) {
    plain { [self = c] in _ = await self.n }
    inherits { [self = c] in use(self) }
}
class Free { init() {}; func a() {}; func b() async {}; var v: Int { 1 }; class func s() {}; @MainActor func onMain() {} }
@MainActor class Bound: Free {
    override init() { super.init(); plain { await ui() }; erased { await ui() } }
    override func a() { plain { await ui() }; erased { await ui() } }
    override func b() async { plain { ui() }; erased { ui() } }
    override var v: Int { plain { await ui() }; return 2 }
    override class func s() { erased { await ui() } }
    override func onMain() { erased { ui() } }
    func own() { erased { ui() } }
}
class Further: Bound { override func a() { erased { await ui() } } }
