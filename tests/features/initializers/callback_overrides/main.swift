let ready = Ready { print("ready") }
let buffer = Buffer<Int> { $0.values.append(7) }
print(ready.count, buffer.count, buffer.values)
_ = NumberReader { print($0) }
