// A program whose main function is async: `$main`, `async_Main` and `main`.
@main struct App {
    static func main() async throws { work() }
}
@MainActor func work() {}
