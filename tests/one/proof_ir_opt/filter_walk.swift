nonisolated(unsafe) var log: [Int] = []

enum Halt: Error { case stop }

@inline(never)
func each(_ values: [Int], _ limit: Int) -> [Int] {
    let xs = values.lazy.filter { x in
        log.append(x)
        return x & 1 == 1
    }
    var result = [Int]()
    for x in xs {
        if x < 0 { continue }
        if x >= limit { break }
        result.append(x)
    }
    return result
}

@inline(never)
func lookup(_ values: [Int], _ candidate: Int) -> Bool {
    var calls = 0
    let xs = values.lazy.filter { x in
        calls += 1
        log.append(x)
        return calls % 3 != 0
    }
    return xs.contains(candidate)
}

@inline(never)
func scan(_ values: [Int], _ limit: Int) throws -> Bool {
    var a = values
    let xs = a.lazy.filter { x in
        log.append(x)
        a.append(x)
        return x % 2 == 0
    }
    return try xs.contains { x in
        log.append(~x)
        if x == 4 { throw Halt.stop }
        return x == limit
    }
}

@inline(never)
func shared(_ a: [UInt8]) -> [UInt8] {
    var it = a.lazy.filter { $0 & 1 == 0 }.makeIterator()
    guard let head = it.next() else { return [] }
    var copy = it
    var result = [head]
    while let next = it.next() {
        result.append(next)
        if next == 4 { break }
    }
    if let x = it.next() { result.append(x) }
    if let x = copy.next() { result.append(x) }
    return result
}

precondition(shared([1, 3, 5]).isEmpty)
precondition(shared([2, 3, 4, 6, 8]) == [2, 4, 6, 4])
let a = [-1, 0, 1, 2, 3, 4, 5, 6]
precondition(each([], 7) == [] && log.isEmpty)
precondition(each(a, 3) == [1] && log == [-1, 0, 1, 2, 3])
log = []
precondition(!lookup([1, 2, 3], 2) && log == [2, 1, 2, 3])
log = []
precondition(lookup([1, 2, 2, 3], 2) && log == [2, 1, 2, 2])
log = []
let found = try! scan(a, 2)
precondition(found && log == [-1, 0, ~0, 1, 2, ~2])
log = []
do {
    _ = try scan(a, 6)
    preconditionFailure()
} catch {
    precondition(log == [-1, 0, ~0, 1, 2, ~2, 3, 4, ~4])
}
print(log)
