let counter = Counter()
await counter.start(4).value
print("count", counter.count)
print("half", try await counter.half(10).value)
do { _ = try await counter.half(3).value } catch { print("no half of 3") }

let queue = WorkQueue()
for number in 0..<3 { queue.enqueue { print("work", number) } }
print("done", await queue.finish())
let sums = await withTaskGroup(of: Int.self) { group in
    for number in 1...4 { group.addTask { number * number } }
    var sum = 0
    for await square in group { sum += square }
    return sum
}
print("squares", sums)
