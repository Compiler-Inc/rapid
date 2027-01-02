protocol Vessel {
    associatedtype Item
    init(_ item: Item)
}

struct Parcel<T>: Vessel {
    let value: T
    let projected: Bool

    init(_ item: T) {
        value = item
        projected = true
    }

    init(direct item: T) {
        value = item
        projected = false
    }
}

func produce<R: Vessel>(_ make: () -> R.Item) -> R { R(make()) }
func produce<U>(_ make: () -> U) -> Parcel<U> { Parcel(direct: make()) }

func forwarded<T>(_ make: () -> T) -> Parcel<T> { produce(make) }

func pass<R: Vessel>(_ value: R) -> R { value }
func pass<T>(_ value: Parcel<T>) -> Parcel<T> { Parcel(direct: value.value) }

let source = { 6 }
let explicit: Parcel<Int> = produce(source)
let inferred = produce(source)
let via = forwarded(source)
let bound: Parcel<Int> = pass(explicit)
print(explicit.projected, inferred.projected, via.projected, bound.projected)
print(explicit.value, inferred.value, via.value, bound.value)
