// Verify exact ARC deinit + defer interleaving across throw, early return, break, continue
var events: [String] = []
final class Tracker {
    let name: String
    init(_ name: String) { self.name = name; events.append("+\(name)") }
    deinit { events.append("-\(name)") }
}

enum E: Error { case stop }

func run(_ fail: Bool) throws -> String {
    let t1 = Tracker("t1")
    defer { events.append("d1(\(t1.name))") }
    do {
        let t2 = Tracker("t2")
        defer { events.append("d2(\(t2.name))") }
        if fail { throw E.stop }
        return t2.name
    } catch {
        events.append("catch")
        defer { events.append("d3") }
        let t3 = Tracker("t3")
        _ = t3.name
        throw error
    }
}

print("r1=\(try! run(false))")
do { _ = try run(true) } catch { events.append("outer-catch") }
print(events.joined(separator: ","))
