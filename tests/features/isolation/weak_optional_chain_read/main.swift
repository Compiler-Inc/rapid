import Foundation

@MainActor
final class Controller {
    var count = 0
    func mark() { count += 1 }
    func run() -> Int {
        let cb: @Sendable () -> Void = { [weak self] in
            MainActor.assumeIsolated {
                self?.mark()
            }
        }
        cb()
        return count
    }
}

@MainActor func test() {
    print(Controller().run())
}

MainActor.assumeIsolated { test() }
