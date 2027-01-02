// withTaskGroup, withCheckedThrowingContinuation, async let with early throw + defer
enum TGError: Error, Equatable { case bad(Int) }

func bridge(_ v: Int) async throws -> Int {
    try await withCheckedThrowingContinuation { cont in
        if v < 0 {
            cont.resume(throwing: TGError.bad(v))
        } else {
            cont.resume(returning: v * 11)
        }
    }
}

func runGroup() async -> Int {
    await withTaskGroup(of: Int.self) { group in
        for i in 1...6 {
            group.addTask {
                await Task.yield()
                return i * i
            }
        }
        var total = 0
        for await val in group { total += val }
        return total
    }
}

func runAsyncLet() async -> String {
    var log: [String] = []
    do {
        async let a = bridge(3)
        async let b = bridge(-2)
        defer { log.append("defer") }
        let sum = try await a + b
        return "sum=\(sum)"
    } catch let e as TGError {
        return "err=\(e)|\(log.joined(separator: ","))"
    } catch {
        return "other"
    }
}

print("group=\(await runGroup())")
print("bridge=\(try! await bridge(4))")
print(await runAsyncLet())
