let values = [7, 8, 9]
let top: Int? = values.reversed().firstIndex(of: 9)
let end: Int = values.reversed().firstIndex(of: 7)!
print(top == 0, end)
print(values.reversed().firstIndex(of: 8) == 1)
