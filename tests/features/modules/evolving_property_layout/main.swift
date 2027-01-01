import Records
var value = Pair(8, 2)
let first = \Pair.first
let second = \Pair.second
let sum = \Pair.sum
let difference = \Pair.difference
print(value[keyPath: first], value[keyPath: second], value[keyPath: sum])
value[keyPath: first] = 11
print(value[keyPath: difference])
value[keyPath: difference] = 5
print(value.first, value.second, value.sum)
