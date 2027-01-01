final class Holder<S>: @unchecked Sendable {
    var value: S
    init(_ value: S) { self.value = value }
}

struct Cell<State>: @unchecked Sendable {
    let holder: Holder<State>
    init(initialState: sending State) { self.holder = Holder(initialState) }
    func access<R, E>(_ body: @Sendable (inout State) throws(E) -> sending R) throws(E) -> sending R where E: Error {
        try body(&holder.value)
    }
}

extension Cell where State == Void {
    init() { self.holder = Holder(()) }
    func access<R>(_ body: @Sendable () throws -> R) rethrows -> R where R: Sendable {
        try body()
    }
}

func runConstrainedExtensionRank() -> Bool {
    let cell = Cell()
    return cell.access { true }
}
