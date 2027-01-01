let queue = JobQueue()
await queue.add(Resize(name: "thumb", width: 640, factor: 0.25))
await queue.add(Upload(parts: 3, broken: nil))
await queue.add(Upload(parts: 6, broken: 4))
print(await queue.report().count)
print(await queue.runAll())
for line in await queue.report() {
    print(line)
}
await queue.add(Resize(name: "thumb", width: -8, factor: 3))
print(await queue.runAll(), await queue.runAll())
print(await queue.report().last ?? "none")
