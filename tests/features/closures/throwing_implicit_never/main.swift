enum Failure: Error { case stopped }

func stop(_ error: Error) throws -> Never {
    try { throw error }()
}

do {
    try stop(Failure.stopped)
} catch {
    print("caught")
}
