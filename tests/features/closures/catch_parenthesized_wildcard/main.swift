struct Boom: Error {}

func mayFail(_ fail: Bool) throws -> Int {
    if fail { throw Boom() }
    return 42
}

func run(_ body: () -> Int) -> Int {
    return body()
}

let a = run {
    do {
        return try mayFail(false)
    } catch (_) {
        return -1
    }
}

let b = run {
    do {
        return try mayFail(true)
    } catch (_) {
        return -1
    }
}

print(a, b)
