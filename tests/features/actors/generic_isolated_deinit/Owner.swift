@MainActor var closed = 0

@available(macOS 15.4, iOS 18.4, *)
@MainActor class Owner<Value: Numbered> {
    let value: Value
    init(_ value: Value) { self.value = value }
    isolated deinit {
        MainActor.preconditionIsolated()
        print("body", value.number)
        closed += 1
    }
}

// The subclass inherits the isolation. Its field must outlive the superclass fields.
@available(macOS 15.4, iOS 18.4, *)
final class Child<Value: Numbered>: Owner<Value> {
    let last = Token(3)
}

@available(macOS 15.4, iOS 18.4, *)
@MainActor func releaseHere() { _ = Owner(Token(1)) }

@available(macOS 15.4, iOS 18.4, *)
@MainActor func handOff() -> Unmanaged<Child<Envelope>> {
    Unmanaged.passRetained(Child(Envelope(token: Token(2))))
}
