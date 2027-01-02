@inline(never)
func add(_ result: inout [Int], _ offset: Int) -> Int {
    var calls = 0
    let mapped = result.lazy.map { value -> Int in
        calls += 1
        return value &+ offset &+ calls
    }
    result.append(contentsOf: mapped)
    result += mapped
    return calls
}

var result = [3, 7, 11]
let original = result
let calls = add(&result, 10)
precondition(calls == 6)
precondition(result == [3, 7, 11, 14, 19, 24, 17, 22, 27])
precondition(original == [3, 7, 11])
var empty = [Int]()
let none = add(&empty, 11)
precondition(none == 0 && empty.isEmpty)
var widened: [Int] = [5]
let bytes: [UInt8] = [1, 3, 5]
widened += bytes.lazy.map { Int($0) * 2 }
precondition(widened == [5, 2, 6, 10])
print(result, widened)
