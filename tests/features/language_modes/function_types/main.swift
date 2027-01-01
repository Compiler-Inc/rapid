let counter = Counter()
for name in names(counter, Step()) { print(name) }
for name in storedNames(counter) { print(name) }
print(counter.add(2))
