func equal<T: Equatable>(
    _ a: @autoclosure () throws -> T,
    _ b: @autoclosure () throws -> T
) -> Bool {
    do { return try a() == b() } catch { return false }
}

func copy<T>(_ value: T) throws -> T { value }

func revised<T>(_ value: T, _ update: (inout T) throws -> Void) throws -> T {
    var result = value
    try update(&result)
    return result
}

enum Fault: Error { case rejected }

func raise(_ n: inout Int) throws {
    if n < 0 { throw Fault.rejected }
    n += 1
}
