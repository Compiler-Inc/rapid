print(either(One(2)), either(nil))
print(longer(One(2)), longer(nil))
print(made(), inParentheses())
print(anyError(), ownError())
print(optional(), anything(), empty())
print(type(of: animal()), animal().output is Dog)

let some: [Int] = Array().filter { $0 > 1 }
let named: [Int: String] = Dictionary().filter { $0.key > 1 }
let slice: ArraySlice<Int> = Array().dropFirst()
print(some, named, slice)
