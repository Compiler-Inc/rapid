@globalActor actor Disk { static let shared = Disk() }
@Disk var writes = 0
@Disk final class File { var data: [Probe] = []; func write(_ i: Int) { data.append(Probe(i)); writes += 1 } }
@Disk func flush(_ f: File) -> Int { let n = f.data.count; f.data = []; return n }
struct Path { @Disk static var open = 0; @Disk func touch() { Path.open += 1 } }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let f = await File()
        await withTaskGroup(of: Void.self) { g in
            for i in 0..<40 { g.addTask { await f.write(i); await Path().touch() } }
        }
        if await flush(f) != 40 { bad += 1 }
    }
    let w = await writes, o = await Path.open
    return "bad \(bad) \(w == rounds * 40) \(o == rounds * 40)"
}
