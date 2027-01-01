let counter = Counter()
let first: Reading = 4
feed(counter, values: [first, first + 3, first * 5])
print(counter.values)
