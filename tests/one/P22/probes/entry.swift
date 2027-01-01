struct Failure: Error {}
@main struct App {
    static func main() throws {
        throw Failure()
    }
}
