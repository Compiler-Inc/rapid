struct Token<T> { let value: T }
infix operator <~: ComparisonPrecedence
func <~ (lhs: Int, rhs: Int) -> Bool { false }
func <~ <T>(lhs: Int, rhs: T) -> Token<T> { Token(value: rhs) }
func read<T>(_ token: Token<T>) -> T { token.value }
let n = 9
print(read(1 <~ n))
