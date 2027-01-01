@MainActor struct Wrapper {
    let build: (Int) -> Int
}
func make() -> Wrapper {
    Wrapper(build: { $0 + 1 })
}
let value = make()
print(type(of: value) == Wrapper.self)
