import Combine

let level = Level<[Int]>([1])
let pulse = Pulse<String>()
var seen: [String] = []
let a = level.sink { seen.append("level \($0)") }
let b = pulse.map { $0.count }.sink { seen.append("pulse \($0)") }
level.send([2, 3])
level.change { $0.append(9) }
level.value.removeFirst()
pulse.send("four")
print(seen, level.value)
a.cancel()
b.cancel()
pulse.send("no")
print(seen.count)
