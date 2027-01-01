func step<State>(_ state: State,
                 using action: @escaping (State, @escaping (State) -> Void) -> Void) {
    action(state) { _ in print("next") }
}

final class Counter {
    private(set) var count = 0

    func advance(_ state: (), _ next: @escaping (()) -> Void) {
        count += 1
        next(state)
    }

    func run() {
        step((), using: self.advance)
    }
}

let counter = Counter()
counter.run()
print(counter.count)
step(7) { n, next in
    print(n)
    next(n + 1)
}
step(((), ())) { state, next in
    next(state)
}
