if #available(macOS 15.4, iOS 18.4, *) {
    releaseHere()
    print("local", closed)
    let object = handOff()
    await Task.detached { object.release() }.value
    for _ in 0..<2000 where closed < 2 {
        try? await Task.sleep(nanoseconds: 1_000_000)
    }
    print("finished", closed)
}
