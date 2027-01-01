enum Failure: Error { case stop }
func makeValue<E: Error>(_ error: E) throws -> Int {
    try { throw error }()
}
func fail(_ error: Failure) throws -> Never {
    try { throw error }()
}
func failHard<E: Error>(_ error: E) -> Never {
    try! { throw error }()
}
do { print(try makeValue(Failure.stop)) } catch { print("caught") }
do { try fail(.stop) } catch { print("never") }
