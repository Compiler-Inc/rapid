import Foundation
// Async typed throws + generic rethrows + defer across await
enum WorkErr: Error, Equatable { case boom(Int) }

var events: [String] = []

func hop(_ v: Int) async -> Int {
    await Task.yield()
    return v * 2
}

func compute(_ n: Int) async throws(WorkErr) -> Int {
    defer { events.append("defer-\(n)") }
    let a = await hop(n)
    events.append("after-hop-\(n)")
    if n < 0 { throw .boom(a) }
    let b = await hop(a + 1)
    return b
}

func applyRethrow<T>(_ xs: [T], _ f: (T) throws -> T) rethrows -> [T] {
    var out: [T] = []
    for x in xs { out.append(try f(x)) }
    return out
}

func runAll() async {
    do {
        let v1 = try await compute(3)
        print("v1=\(v1)")
        _ = try await compute(-4)
        print("unreachable")
    } catch {
        print("caught=\(error)")
    }
    print(events.joined(separator: ","))
    let doubled = applyRethrow([1, 2, 3]) { $0 * 3 }
    print("rethrow=\(doubled)")
    do {
        _ = try applyRethrow([1, -1, 2]) { x in
            if x < 0 { throw WorkErr.boom(x) }
            return x
        }
    } catch let e as WorkErr {
        print("rethrow-err=\(e)")
    } catch {
        print("other")
    }
}

let sem = DispatchSemaphore(value: 0)
Task {
    await runAll()
    sem.signal()
}
sem.wait()
