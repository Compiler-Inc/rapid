// The actor of a closure, from source: where each parameter lets it run, and when it uses the actor around it.
@MainActor func ui() {}
@concurrent nonisolated func work() async {}
nonisolated func plain(_ f: @escaping () async -> Void) {}
nonisolated func sent(_ f: sending @escaping () async -> Void) {}
nonisolated func anywhere(_ f: @escaping @Sendable () async -> Void) {}
nonisolated func erased(_ f: @escaping @isolated(any) () async -> Void) {}
nonisolated func erasedSent(_ f: sending @escaping @isolated(any) () async -> Void) {}
nonisolated func erasedAnywhere(_ f: @escaping @Sendable @isolated(any) () async -> Void) {}
nonisolated func erasedHere(_ f: () -> Void, _ g: @isolated(any) () -> Void) {}
nonisolated func inherits(@_inheritActorContext _ f: sending @escaping @isolated(any) () async -> Void) {}
nonisolated func inheritsAnywhere(@_inheritActorContext _ f: @escaping @Sendable () async -> Void) {}
nonisolated func keeps(@_inheritActorContext(always) _ f: sending @escaping @isolated(any) () async -> Void) {}
nonisolated func gives<T>(@_inheritActorContext _ f: sending @escaping @isolated(any) () async -> T) {}
nonisolated func nobody() {
    plain { await work() }; sent { await work() }; anywhere { await work() }; erased { await work() }
    erasedSent { await work() }; erasedAnywhere { await work() }; inherits { await work() }; keeps { await work() }
    erasedSent { @MainActor in ui() }; inherits { @MainActor in ui() }
}
@MainActor func main() {
    plain { ui() }; sent { await ui() }; anywhere { await ui() }; erased { ui() }
    erasedSent { await ui() }; erasedAnywhere { await ui() }; inherits { ui() }; inheritsAnywhere { ui() }; keeps { ui() }
    erasedHere({ ui() }, { ui() })
}
nonisolated func results(_ n: Int) { gives { 1 }; gives { n }; gives { await work() }; gives { "" } }
@MainActor func mainResults(_ n: Int) { gives { 1 }; gives { n }; gives { ui() } }
actor Counter {
    var n = 0
    func unused() {
        plain { await work() }; erased { await work() }; erasedSent { await work() }; inherits { await work() }
        keeps { await work() }; plain { await ui() }
    }
    func used() {
        plain { _ = self.n }; sent { _ = await self.n }; anywhere { _ = await self.n }; erased { _ = self.n }
        erasedSent { _ = await self.n }; inherits { _ = self.n }; inheritsAnywhere { _ = self.n }; keeps { _ = self.n }
        gives { self.n }
    }
    func listed() {
        plain { [self] in _ = n }; plain { [self] in await work() }; plain { [weak self] in _ = await self?.n }
        plain { [me = self] in _ = await me.n }; inherits { [self] in _ = n }; inherits { [weak self] in _ = await self?.n }
        plain { [self] in plain { _ = self.n } }
        plain { [weak self] in guard let self else { return }; plain { _ = await self.n } }
    }
    func nested() {
        plain { plain { _ = self.n } }; plain { plain { await work() } }; inherits { inherits { _ = self.n } }
        plain { let g = { _ = self.n }; g() }
        plain { let g = { }; g(); await work() }
    }
}
func given(_ c: isolated Counter) {
    plain { _ = c.n }; plain { await work() }; plain { [c] in _ = await c.n }; plain { plain { _ = c.n } }
    inherits { _ = c.n }; inherits { await work() }; erasedSent { _ = await c.n }
}
