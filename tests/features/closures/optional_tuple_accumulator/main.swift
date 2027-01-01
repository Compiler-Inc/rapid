func fold<Value, State>(_ initial: State, _ first: Value, _ second: Value,
                        _ step: (State, Value) -> State) -> State {
    step(step(initial, first), second)
}

let adjacent = fold(nil, 7, 11) { pair, value in (pair?.1, value) }
print(adjacent!.0 ?? -1, adjacent!.1)

let reversed = fold(nil, 2, 5) { ($1, $0?.0) }
print(reversed!.0, reversed!.1 ?? -1)

let history = fold(nil, 3 as Int?, 8 as Int?) { state, value in
    return (oldest: state?.recent, recent: state?.current, current: value)
}
let oldest: Int? = history!.oldest
let recent: Int? = history!.recent
print(oldest ?? -1, recent ?? -1, history!.current ?? -1)
