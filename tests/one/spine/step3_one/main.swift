var a = metered(5)
let b = Meter(from: 10)
print(a.count, b.count, a.plus(b))
a.add(4)
print(a.count, a, MemoryLayout<Meter>.size)
let all: [Any] = [a, b]
print(all.count, all[0] is Meter, (all[1] as! Meter).count)
