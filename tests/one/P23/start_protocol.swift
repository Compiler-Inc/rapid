protocol Runs { init() }
extension Runs { static func main() async throws { } }
@main struct App: Runs { init() {} }
