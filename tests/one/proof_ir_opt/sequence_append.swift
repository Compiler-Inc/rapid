@inline(never)
func extend(_ a: inout [Int], _ first: Int, _ limit: Int, _ step: Int, _ n: Int) {
    let run = repeatElement(first, count: n)
    a += run
    a.append(contentsOf: stride(from: first, to: limit, by: step))
    a.append(contentsOf: run)
}

var numbers = [17]
let initial = numbers
extend(&numbers, -1, 3, 1, 2)
precondition(numbers == [17, -1, -1, -1, 0, 1, 2, -1, -1])
let saved = numbers
extend(&numbers, 9, 0, -3, 0)
extend(&numbers, 8, 8, 1, 0)
extend(&numbers, 0, 5, 2, 0)
precondition(numbers == saved + [9, 6, 3, 0, 2, 4])
precondition(initial == [17] && saved.count == 9)
var bytes = [UInt8]()
bytes += repeatElement(UInt8(39), count: 73)
precondition(bytes.count == 73 && bytes[72] == 39)
print(numbers.count, bytes.count)
