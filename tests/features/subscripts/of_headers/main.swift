import Foundation

let notes = Notes()
notes.change()
print(notes.rows[0], notes.rows[1], (notes.rows[3] as! NSMutableArray).map { "\($0)" })
print(notes.names.count, notes.names["two"] ?? "none", notes.names["one"] ?? "none")
print(notes.order.map { "\($0)" })
let words = NSMutableDictionary()
for word in ["a", "b", "a"] { words.count(word) }
print(words["a"] ?? 0, words["b"] ?? 0, words["c"] ?? 0)
