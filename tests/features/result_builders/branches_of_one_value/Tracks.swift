// The parts of both branches must have the same Value, which can only be compared once the other branch is known.
protocol Animatable {}
extension Double: Animatable {}
extension Int: Animatable {}

protocol Track {
    associatedtype Value
    var end: Value { get }
}

struct Linear<Value: Animatable>: Track {
    var end: Value
    init(_ end: Value) { self.end = end }
}

struct Cubic<Value: Animatable>: Track {
    var end: Value
    init(_ end: Value) { self.end = end }
}

struct Pair<First: Track, Second: Track>: Track where First.Value == Second.Value {
    var first: First
    var second: Second
    var end: Second.Value { second.end }
}

@resultBuilder
struct TrackBuilder<Value> where Value: Animatable {
    static func buildExpression<T: Track>(_ track: T) -> T where Value == T.Value { track }
    static func buildPartialBlock<T: Track>(first: T) -> T where Value == T.Value { first }
    static func buildPartialBlock<A: Track, B: Track>(accumulated: A, next: B) -> Pair<A, B>
    where A.Value == Value, B.Value == Value { Pair(first: accumulated, second: next) }
    static func buildEither<First: Track, Second: Track>(first: First) -> TrackBuilder<Value>.Either<Value, First, Second>
    where Value == First.Value, First.Value == Second.Value { Either(first: first, second: nil) }
    static func buildEither<First: Track, Second: Track>(second: Second) -> TrackBuilder<Value>.Either<Value, First, Second>
    where Value == First.Value, First.Value == Second.Value { Either(first: nil, second: second) }
}

extension TrackBuilder {
    struct Either<Kind, First: Track, Second: Track>: Track where Kind == First.Value, First.Value == Second.Value {
        typealias Value = Kind
        var first: First?
        var second: Second?
        var end: Kind { first?.end ?? second!.end }
    }
}

func run<Value: Animatable, T: Track>(_ start: Value, @TrackBuilder<Value> _ tracks: (Value) -> T) -> String
where T.Value == Value {
    let made = tracks(start)
    return "\(type(of: made)) \(made.end)"
}

func two(_ on: Bool) -> String {
    run(1.0) { _ in if on { Linear(0.5) } else { Cubic(2.5) } }
}

func three(_ on: Bool, _ far: Bool) -> String {
    run(1) { start in
        Linear(start)
        if on { Linear(2) } else if far { Cubic(3) } else { Linear(4) }
    }
}

@TrackBuilder<Double>
func some(_ on: Bool) -> some Track { if on { Linear(1.5) } else { Cubic(2.5) } }
