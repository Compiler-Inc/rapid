var sum = 0
for try await v in Runner().pair(3) {
    sum += v
}
print(sum)
var sum2 = 0
for try await v in Counter(start: 4).withCounter(1) {
    sum2 += v
}
print(sum2)
