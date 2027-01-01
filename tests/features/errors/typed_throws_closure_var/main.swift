let fn: (Int) throws(Err) -> Int = { x in
    if x < 0 { throw .bad }
    return x * 2
}
let ok: (Int) throws(Err) -> Int = { x in x + 1 }

do {
    print(try fn(3), try ok(4))
    _ = try fn(-1)
} catch {
    print("caught", error == .bad)
}
