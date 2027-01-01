@inline(never) func id<T>(_ x: T) -> T { x }

var out: [Int] = []
for x in stride(from: id(0), to: id(10), by: id(3)) { out.append(x) }
print("s1:\(out)")

out = []
for x in stride(from: id(10), to: id(0), by: id(-3)) { out.append(x) }
print("s2:\(out)")

out = []
for x in stride(from: id(-5), to: id(6), by: id(3)) { out.append(x) }
print("s3:\(out)")

out = []
for x in stride(from: id(5), to: id(5), by: id(1)) { out.append(x) }
print("s4:\(out)")

out = []
for x in stride(from: id(5), to: id(0), by: id(1)) { out.append(x) }
print("s5:\(out)")

out = []
for x in stride(from: id(0), through: id(9), by: id(3)) { out.append(x) }
print("s6:\(out)")

out = []
for x in stride(from: id(0), through: id(10), by: id(3)) { out.append(x) }
print("s7:\(out)")

out = []
for x in stride(from: id(9), through: id(0), by: id(-3)) { out.append(x) }
print("s8:\(out)")

out = []
for x in stride(from: id(5), through: id(5), by: id(1)) { out.append(x) }
print("s9:\(out)")

out = []
for x in stride(from: id(5), through: id(5), by: id(-1)) { out.append(x) }
print("s10:\(out)")

// Indices on empty, normal, and sliced arrays
let empty: [Int] = []
var es = 0
for i in empty.indices { es &+= i }
let arr = [10, 20, 30, 40, 50, 60]
let sl = arr[2..<5]
var idxs: [Int] = []
var vals: [Int] = []
for i in sl.indices { idxs.append(i); vals.append(sl[i]) }
print("idx:\(es),\(idxs),\(vals),\(sl.startIndex),\(sl.endIndex)")
