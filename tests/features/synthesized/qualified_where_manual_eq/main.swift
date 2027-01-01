public protocol OutcomeProtocol {
    associatedtype Value
    associatedtype Error: Swift.Error
}

public enum Outcome<Value, Error: Swift.Error>: OutcomeProtocol {
    case ok(Value)
    case fail(Error)
    public typealias Success = Value
    public typealias Failure = Error
}

struct SampleErr: Error, Equatable {
    let code: Int
}

extension Outcome where Outcome.Success: Equatable, Outcome.Failure: Equatable {
    public static func == (lhs: Outcome<Value, Error>, rhs: Outcome<Value, Error>) -> Bool {
        switch (lhs, rhs) {
        case let (.ok(a), .ok(b)): return a == b
        case let (.fail(a), .fail(b)): return a == b
        default: return false
        }
    }
}

extension Outcome: Equatable where Outcome.Success: Equatable, Outcome.Failure: Equatable {}

let a: Outcome<Int, SampleErr> = .ok(7)
let b: Outcome<Int, SampleErr> = .ok(7)
let c: Outcome<Int, SampleErr> = .ok(8)
let d: Outcome<Int, SampleErr> = .fail(SampleErr(code: 1))
let e: Outcome<Int, SampleErr> = .fail(SampleErr(code: 1))
let f: Outcome<Int, SampleErr> = .fail(SampleErr(code: 2))
print(a == b, a == c, d == e, d == f, a == d)
