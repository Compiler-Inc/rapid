func inspect(_ value: @autoclosure () throws -> Any?) {
    print((try? value()) == nil)
}

func half(_ x: Int) -> Int? { x % 2 == 0 ? x / 2 : nil }
func twice(_ x: Int) -> Int? { x * 2 }
func count() -> Int? { 8 }

func run() {
    inspect(try combine(adapt(half), twice)(6))
    inspect(try combine(half, adapt(twice))(5))
    inspect(reader { 3 }())
    let assigned: Any? = reader(count)()
    print(assigned as? Int ?? 0)

    let guarded: Any? = try? combine(half, twice)(7)
    print(guarded == nil)
    let saved = combine(half, twice)
    inspect(try saved(8))
    let concrete: Int? = try? combine(half, twice)(8)
    print(concrete ?? 0)
}

run()
