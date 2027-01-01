infix operator <~>: AdditionPrecedence
func <~> <T, U>(input: T, apply: (T) -> U) -> U { apply(input) }
func twice<T>(_ input: T) -> [T] { [input, input] }
let run = { (s: String) in
    s <~> { $0.reversed().lazy } <~> { $0.count } <~> twice
}
print(run("word"))
