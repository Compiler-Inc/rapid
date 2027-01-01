import Foundation

nonisolated func onMain() -> Bool { pthread_main_np() != 0 }

nonisolated protocol Sent: Sendable {}

nonisolated class Root {
    init() {}
}
