let greeting = "hello"
runPlain { print("plain", greeting) }
runSendable { print("sendable") }
runEscaping { print("escaping") }
print(combine({ $0 * 10 + $1 }, 4, 2))
print(sum({ pair in pair.0 + pair.1 }, (3, 4)))
var work: () -> Void = { print("old", greeting) }
replace(&work)
work()
print(change({ $0 += 5 }, 1))
print(keep { print("never") })
print(either(false, 2 > 1))
