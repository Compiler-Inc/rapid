enum Fault: Error, Equatable {
    case tooBig(Int)
    case empty
}

final class Trace: Error {
    let text: String
    init(_ text: String) { self.text = text }
    deinit { print("free \(text)") }
}

func small(_ n: Int) throws -> Int {
    if n > 9 { throw Fault.tooBig(n) }
    if n < 0 { throw Trace("negative \(n)") }
    return n * 2
}

func text(_ n: Int) throws(Fault) -> String {
    if n == 0 { throw .empty }
    return "text \(n)"
}

/// The closure stands for a function that throws a generic error: any Error goes through memory.
func outcome(_ n: Int) -> Result<Int, any Error> { Result { try small(n) } }
func outcomes(_ all: [Int]) -> [Result<String, any Error>] { all.map { n in Result { "<\(try small(n))>" } } }

struct Attempt<Value, Failure: Error> {
    var tries = 0
    var value: Value?
    var failure: Failure?

    /// An error whose size is known only while the program runs is caught here.
    mutating func run(_ body: () throws(Failure) -> Value) -> Bool {
        tries += 1
        do {
            value = try body()
            failure = nil
        } catch {
            failure = error
            return false
        }
        return true
    }
}

func failure<Value, Failure: Error>(of body: () throws(Failure) -> Value, _ note: (String) -> Void) -> Failure? {
    do {
        _ = try body()
        note("passed")
    } catch {
        note("failed")
        return error
    }
    return nil
}
