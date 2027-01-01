// What the parameters of the first value of a chain are, only the end of the chain says, or the place where it stands.
struct Erased<Output, Failure> {
    var output: Output?
    func only() -> Erased { self }
    func map<T>(_ change: (Output) -> T) -> Erased<T, Failure> { Erased<T, Failure>(output: output.map(change)) }
}

protocol Source {
    associatedtype Output
    associatedtype Failure
    var output: Output? { get }
}

extension Source {
    func erased() -> Erased<Output, Failure> { Erased(output: output) }
}

struct Nothing<Output, Failure>: Source {
    var output: Output? { nil }
}

struct One<Output>: Source {
    typealias Failure = Never
    var output: Output?
    init(_ output: Output) { self.output = output }
}

struct Broken<Output, Failure: Error>: Source {
    var error: Failure
    var output: Output? { nil }
    init(_ error: Failure) { self.error = error }
}

struct Lost: Error {}
class Animal {}
final class Dog: Animal {}

func nothing<T>() -> Nothing<T, Never> { Nothing() }

func either(_ one: One<Int>?) -> Erased<Int, Never> { one?.erased() ?? Nothing().erased() }
func longer(_ one: One<Int>?) -> Erased<String, Never> { (one?.erased() ?? Nothing().erased()).only().map { "<\($0)>" } }
func made() -> Erased<String, Never> { nothing().erased().only().only() }
func inParentheses() -> Erased<[String], Never> { (Nothing()).erased() }

// Alone the first value would have another type than the place can take.
func anyError() -> Erased<Int, any Error> { Broken(Lost()).erased() }
func ownError() -> Erased<Int, Lost> { Broken(Lost()).erased() }
func optional() -> Erased<Int?, Never> { One(1).erased() }
func anything() -> Erased<Any, Never> { One("x").erased() }
func animal() -> Erased<Animal, Never> { One(Dog()).erased() }
func empty() -> Erased<[Int], Never> { One([]).erased() }
