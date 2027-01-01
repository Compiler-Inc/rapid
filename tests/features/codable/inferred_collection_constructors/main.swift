import Foundation

struct Row: Codable {
    var fields = [String](repeating: "x", count: 4)
    var scores = [String: Int](minimumCapacity: 2)
}

var row = Row()
row.scores["a"] = 7
let bytes = try JSONEncoder().encode(row)
let copy = try JSONDecoder().decode(Row.self, from: bytes)
print(copy.fields.count, copy.scores["a"]!)
