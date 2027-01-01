var errands: Errands? = Errands()
print(errands!.isIdle)
errands!.start { print("ran", Task.isCancelled) }
print(errands!.isIdle)
while !errands!.isIdle { await Task.yield() }
let gate = Task { () -> Bool in
    while !Task.isCancelled { await Task.yield() }
    return true
}
errands!.start {
    while !Task.isCancelled { await Task.yield() }
    print("stopped")
    gate.cancel()
}
errands = nil
print(await gate.value)
