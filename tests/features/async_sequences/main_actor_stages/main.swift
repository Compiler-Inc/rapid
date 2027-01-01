let c = Counter()
let s = AsyncStream<Int> { for i in 0..<5 { $0.yield(i) }; $0.finish() }
print(await c.run(s), c.total)
print(await c.ticks(1))
