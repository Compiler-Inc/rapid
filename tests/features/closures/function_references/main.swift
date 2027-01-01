let tally = Tally(total: 50)
let twice = DoubleTally(total: 1)
print(transform([4, -5, 6], triple))
print(transform([4, -5, 6], tally.add), tally.total)
for change in changes(for: twice) { print(transform([10, 20], change)) }
print(twice.total)
print(addTwice(tally, 3), addTwice(twice, 3))
print(buildAll(Offset.init(amount:), [1, 2, -30]))
print([3, 9, 27].reduce(1, +), [5, 1, 4].sorted(by: >))
