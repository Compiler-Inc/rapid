let stream = AsyncStream<Int> { cont in
    cont.yield(3)
    cont.yield(4)
    cont.yield(5)
    cont.finish()
}
let total = (try? await Collector().sum(stream)) ?? -1
print(total)
