import SwiftUI

struct Flags {
    var on = State(initialValue: false)
    var level = State<Double>(initialValue: 0.5)
    var names: State<[String]>
}

func flags(_ names: [String]) -> Flags { Flags(names: State(initialValue: names)) }

func values(_ flags: Flags) -> (Bool, Double, [String]) {
    (flags.on.wrappedValue, flags.level.wrappedValue, flags.names.wrappedValue)
}

func boxed<T>(_ value: T) -> State<T> { State(initialValue: value) }
