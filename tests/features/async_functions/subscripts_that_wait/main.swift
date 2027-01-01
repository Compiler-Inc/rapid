let full = Shelf(items: [4, 5]), empty = Shelf(items: [])
print(await all(full, 1), await all(full, 2), await all(empty, 0))
print(await orElse(full), await orElse(empty))
print(await sum(full, 1), await sum(full, 7))
print(await through(Room(full)), await through(nil), await through(Room(empty)))
print(try await inClosure(full))
do { print(try await inClosure(Shelf(items: [1]))) } catch { print(error) }
