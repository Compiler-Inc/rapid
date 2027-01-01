func apply<T>(_ data: T, _ actions: ((T) -> T, (T) -> T)) -> T {
    actions.1(actions.0(data))
}
func add(_ value: Int) -> Int { value + 1 }
func twice(_ value: Int) -> Int { value * 2 }
let actions = (add, twice)
print(apply(6, actions))
print(apply(3, (twice, add)))

func shifted(_ step: Int) -> ((Int) -> Int, (Int) -> Int) {
    ({ $0 + step }, { $0 * step })
}
print(apply(4, shifted(3)))
