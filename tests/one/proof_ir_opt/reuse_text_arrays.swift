@inline(never)
func require(_ condition: Bool) { precondition(condition) }

@inline(never)
func clear(_ values: inout [String], _ keep: Bool) {
    values.removeAll(keepingCapacity: keep)
}

@inline(never)
func clearParts(_ parts: inout [Substring], _ marks: inout [Character]) {
    parts.removeAll(keepingCapacity: true)
    marks.removeAll(keepingCapacity: true)
}

var values: [String] = []
clear(&values, true)
require(values.isEmpty)
values.reserveCapacity(32)
let space = values.capacity
for pass in 0..<40 {
    values.append("row \(pass) with a long, shared prefix")
    values.append("e\u{301}💡")
    values.append("")
    clear(&values, true)
    require(values.count == 0)
    require(values.capacity == space)
}
values.append("contents of the original allocation")
let saved = values
clear(&values, true)
values.append("replacement")
require(saved == ["contents of the original allocation"])
require(values == ["replacement"])
clear(&values, false)
require(values.isEmpty)
require(values.capacity == 0)

let source = "ab💡" + String(repeating: "e\u{301}", count: 20)
let longMark = Character("a" + String(repeating: "\u{301}", count: 24))
var parts: [Substring] = []
var marks: [Character] = []
parts.reserveCapacity(8)
marks.reserveCapacity(8)
let p = parts.capacity
let m = marks.capacity
for _ in 0..<8 {
    parts.append(source.dropFirst())
    marks.append(longMark)
    clearParts(&parts, &marks)
    require(parts.isEmpty)
    require(marks.isEmpty)
    require(parts.capacity == p)
    require(marks.capacity == m)
}
parts.append(source.dropLast())
marks.append(longMark)
let oldParts = parts
let oldMarks = marks
clearParts(&parts, &marks)
require(oldParts[0] == source.dropLast())
require(oldMarks[0] == longMark)
require(parts.isEmpty)
require(marks.isEmpty)
