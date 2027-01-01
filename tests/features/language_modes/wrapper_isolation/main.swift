MainActor.assumeIsolated {
    for name in isolationNames() { print(name.contains("MainActor"), name.contains("String") || name.contains("Screen")) }
    print(use())
}
