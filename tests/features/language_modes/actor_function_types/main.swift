MainActor.assumeIsolated {
    for name in handlerNames() { print(name) }
    print(runAll(), publicHandler({}, {}))
    let kept = passThrough { $0 }
    print(kept(3))
}
