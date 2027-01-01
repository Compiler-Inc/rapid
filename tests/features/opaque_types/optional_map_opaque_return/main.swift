struct Box {
    enum State: Sendable {
        case empty
        case evaluated(any Sequence<Int> & Sendable)
    }

    var state: State?

    var items: (some Sequence<Int>)? {
        state.map { s in
            guard case let .evaluated(xs) = s else {
                return AnySequence<Int>([])
            }
            return AnySequence(xs)
        }
    }

    var uncheckedItems: (some Sequence<Int>)? {
        state.flatMap { s in
            if case let .evaluated(xs) = s {
                return AnySequence(xs)
            }
            return nil
        }
    }
}

let b = Box(state: .evaluated([10, 20, 30]))
print(Array(b.items!))
print(Array(b.uncheckedItems!))
let e = Box(state: .empty)
print(Array(e.items!))
print(e.uncheckedItems == nil)
