enum Event: Sendable {
    case text(String)
    case move(x: Int, y: Int)
    case stop
}
func events(_ e: [Event]) -> AsyncStream<Event> {
    AsyncStream { c in
        for x in e { c.yield(x) }
        c.finish()
    }
}
