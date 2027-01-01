struct State { var list: [Int] }
func arrange(_ initial: State, _ values: [Int]) -> State {
    var state = initial
    if state.list.isEmpty {
        state.list = values.map { $0 + 1 }
    } else if state.list.count < 10 {
        state.list.insert(contentsOf: values.map { $0 + 1 }, at: 0)
    }
    return state
}
print(arrange(State(list: []), [1, 2]).list)
print(arrange(State(list: [3]), [1, 2]).list)
