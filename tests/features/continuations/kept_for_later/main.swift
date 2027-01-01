let r = Router()
print(try await r.request { id in Task { await r.answer(id, "reply \(id)") } })
do { _ = try await r.request { _ in Task { await r.close() } } } catch { print(error) }
let m = Machine()
let mt = Task { try await m.value() }
while await !m.isWaiting { await Task.yield() }
do { _ = try await m.value() } catch { print(error) }
await m.finish(12)
print(try await mt.value, try await m.value())
let ch = Channel<Int>()
let reader = Task { var s: [Int] = []; while let x = await ch.receive() { s.append(x) }; return s }
for i in 0..<5 { await ch.send(i); await Task.yield() }
await ch.close()
print(await reader.value)
print(try await run(3), (try? await run(0)) as Any, await held())
let q = Queue()
print(await q.push(3), await q.push("s"), await q.push([1.5]))
func go() async throws { var c = await Clock(from: 5); await c.bump(); print(await Clock.zero(), await c.now, try await c.risky, await c[3], try await Late("l").v) }
try await go()
