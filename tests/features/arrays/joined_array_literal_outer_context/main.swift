let words: [UInt] = [1, 0, 0, 0]
print(words.elementsEqual([1] + Array(repeating: 0, count: 3)))
print(words.elementsEqual(Array(repeating: 0, count: 3) + [1]))

let reversed: [UInt] = [0, 0, 0, 1]
print(reversed.elementsEqual(Array(repeating: 0, count: 3) + [1]))

struct Words: RandomAccessCollection {
    let items: [UInt]
    var startIndex: Int { 0 }
    var endIndex: Int { items.count }
    subscript(_ i: Int) -> UInt { items[i] }
}

let custom = Words(items: [7, 0, 0])
print(custom.elementsEqual([7] + Array(repeating: 0, count: 2)))
print(custom.elementsEqual(Array(repeating: 7, count: 1) + [0, 0]))
print(custom.elementsEqual([7] + Array(repeating: 1, count: 2)))
