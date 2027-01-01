MainActor.assumeIsolated {
    for name in initNames() { print(name) }
    print(sum())
}
