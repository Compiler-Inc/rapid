let s = Screen()
print(await s.refresh())
do { print(try await s.chain()) } catch { print(error) }
print(await s.rethrown())
print(await s.nested())
let c = Cache()
print(await c.both())
print(await c.to(s))
print(log.sorted())
