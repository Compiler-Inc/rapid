@inline(never)
func place<T>(_ item: T, in a: inout [T], at i: Int) {
    a.replaceSubrange(i..<i, with: CollectionOfOne(item))
}

@inline(never)
func replace(_ a: inout [Int], _ i: Int, _ j: Int) {
    a.replaceSubrange(i..<j, with: CollectionOfOne(-7))
}

var values: [Int] = []
place(90, in: &values, at: 0)
values.reserveCapacity(50)
place(30, in: &values, at: 0)
place(50, in: &values, at: 1)
place(100, in: &values, at: values.count)
precondition(values == [30, 50, 90, 100])

let snapshot = values
place(40, in: &values, at: 1)
precondition(snapshot == [30, 50, 90, 100])
precondition(values == [30, 40, 50, 90, 100])
replace(&values, 1, 4)
precondition(values == [30, -7, 100])

var long = Array(0..<100)
long.reserveCapacity(256)
place(-1, in: &long, at: 0)
precondition(long.count == 101 && long[0] == -1 && long[100] == 99)
for i in 1..<long.count { precondition(long[i] == i - 1) }

var text = ["one", "three"]
place("two", in: &text, at: 1)
precondition(text == ["one", "two", "three"])

struct Line {
    var data: [UInt16]
    mutating func extend(_ x: UInt16) {
        let i = data.count
        data.replaceSubrange(i..<i, with: CollectionOfOne(x))
    }

    @inline(never)
    mutating func insertBeforeTail(_ x: UInt16, growing: Bool) {
        let i = data.count
        if growing { data.append(900) }
        data.replaceSubrange(i..<i, with: CollectionOfOne(x))
    }
}
var line = Line(data: [100])
for i in 0..<201 { line.extend(UInt16(i)) }
precondition(line.data.count == 202)
for i in 0..<201 { precondition(line.data[i + 1] == UInt16(i)) }

let saved = line
line.insertBeforeTail(700, growing: false)
line.data.reserveCapacity(512)
line.insertBeforeTail(800, growing: true)
precondition(saved.data.count == 202)
precondition(line.data.count == 205)
precondition(line.data[202] == 700 && line.data[203] == 800 && line.data[204] == 900)
