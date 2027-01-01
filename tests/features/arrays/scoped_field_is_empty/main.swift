struct Stack {
    var values: [Int]
    mutating func take() -> Int {
        precondition(!values.isEmpty)
        return values.removeLast()
    }
}
var stack = Stack(values: [3, 5])
print(stack.take(), stack.take())
