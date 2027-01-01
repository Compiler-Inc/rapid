func next(_ s: State) -> State {
    return State(mode: s.armed ? .fast : .off, armed: s.urgent, limit: s.limit, urgent: s.armed)
}

func limit(_ s: State) -> Int {
    return s.limit ?? -1
}
