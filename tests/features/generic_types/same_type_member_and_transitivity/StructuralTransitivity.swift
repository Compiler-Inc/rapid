/// Structural same-type transitivity: `OptRep.Value == Rep.Value?` and
/// `Wrapped.RawValue.OptRep.Value == Wrapped.RawValue?` imply
/// `Wrapped.RawValue.Rep.Value == Wrapped.RawValue`.
protocol SlotStorage {
    associatedtype Value
    init(_ value: Value)
    func load() -> Value
}

protocol SlotValue {
    associatedtype Rep: SlotStorage
}

protocol OptionalSlotValue: SlotValue {
    associatedtype OptRep: SlotStorage where OptRep.Value == Rep.Value?
}

struct OptionalRawSlot<Wrapped>: SlotStorage
where
    Wrapped: RawRepresentable,
    Wrapped.RawValue: OptionalSlotValue,
    Wrapped.RawValue.OptRep.Value == Wrapped.RawValue?
{
    typealias Value = Optional<Wrapped>
    typealias Store = Wrapped.RawValue.OptRep

    var store: Store

    init(_ value: Optional<Wrapped>) {
        self.store = Store(value?.rawValue)
    }

    func load() -> Optional<Wrapped> {
        store.load().flatMap(Wrapped.init(rawValue:))
    }
}

struct IntSlot: SlotStorage {
    var value: Int
    init(_ value: Int) { self.value = value }
    func load() -> Int { value }
}

struct OptIntSlot: SlotStorage {
    var value: Int?
    init(_ value: Int?) { self.value = value }
    func load() -> Int? { value }
}

extension Int: OptionalSlotValue {
    typealias Rep = IntSlot
    typealias OptRep = OptIntSlot
}

enum Code: Int {
    case alpha = 1
    case beta = 2
}
