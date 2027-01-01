func first(_ make: (() throws -> Int)?, _ other: (() -> Int)?) rethrows -> Int {
    return try make?() ?? other?() ?? 0
}

func again(_ make: () throws -> Int) rethrows -> Int {
    return try make()
}

func forward(_ make: () throws -> Int) rethrows -> Int {
    return try again(make) + again { try make() }
}

func forwarding() -> [String] {
    let bad: () throws -> Int = { throw Failure(name: "forwarding") }
    var lines: [String] = []
    do { lines.append("value \(try first(bad, { 1 }))") } catch { lines.append("caught in first") }
    do { lines.append("value \(try forward(bad))") } catch { lines.append("caught in forward") }
    do { lines.append("value \(try forward { throw Failure(name: "closure") })") } catch { lines.append("caught in closure") }
    lines.append("value \(forward { 4 })")
    return lines
}
