let numbers = [31, -47, 0]
for key in [0, 1, 2, 3, -1] {
    let result = lookup(key, in: numbers)
    print(key, value(of: result, fallback: 99))
}
print(shout(makeTitle("hello")))
print(shout(makeTitle("")))
print(shout(.text("a title long enough to live on the heap")))
if case .found(let number) = lookup(1, in: numbers) {
    print("direct", number)
}
