print(pullInt(Well(depth: 4), 2), pullInt(makeWell(12), 5), pullAll([Well(depth: 1), Well(depth: 30), makeWell(3)]))
print(pullAny(Constant(value: "a value")), pullAny(Constant(value: [1, 2])))
print(try folded(Well(depth: 12)), folded(Constant(value: 1.5)))
do { print(try folded(Well(depth: 21))) } catch { print(error) }
do { print(try folded(Archive(name: "x"))) } catch { print(error) }
print(reported(Archive(name: "ledger"), 3), reported(Archive(name: "ledger"), 9))
let cached = Cached(Names())
print(try await fetchTwice(cached, 5), await cached.hits, try await fetchTwice(Names(), 2))
do { print(try await fetchTwice(cached, -4)) } catch { print(error) }
