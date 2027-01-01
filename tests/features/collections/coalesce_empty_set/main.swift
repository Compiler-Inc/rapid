var table: [String: Set<String>] = [:]
table["a"] = ["z"]
let values = table["a"] ?? []
let empty = table["b"] ?? []
print(values.count, empty.count)
