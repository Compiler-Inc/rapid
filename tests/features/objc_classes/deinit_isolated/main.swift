import Foundation

@MainActor func open() { _ = Panel(name: "first") }
open()
print("open", panels)

var second: Panel? = Panel(name: "second")
print("open", panels)
nonisolated(unsafe) let given = Unmanaged.passRetained(second!)
second = nil
await Task.detached { given.release() }.value
while panels > 0 { await Task.yield() }
print("end", panels)
