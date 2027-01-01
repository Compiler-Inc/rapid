func apply<T>(_ changes: ((T) -> T)..., finish: @escaping (T) -> T = { $0 }) -> (T) -> T {
    return { start in
        finish(changes.reduce(start) { value, step in step(value) })
    }
}

func apply<T>(_ changes: ((T) throws -> T)..., finish: @escaping (T) throws -> T = { $0 }) -> (T) throws -> T {
    return { start in
        try finish(changes.reduce(start) { value, step in try step(value) })
    }
}

func bump(_ x: Int) -> Int { x + 2 }
func twice(_ x: Int) throws -> Int { x * 2 }

print(try apply(bump, twice) { $0 + 3 }(5))
print(apply(bump, bump) { $0 * 3 }(5))
print(try apply(twice, finish: bump)(5))
