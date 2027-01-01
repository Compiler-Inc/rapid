import Foundation

func onMain() -> Bool { pthread_main_np() != 0 }

protocol Shows {
    @MainActor func show(_ x: Int) -> Bool
    @MainActor func put(_ x: Int) async -> Bool
    @MainActor func fill(_ x: Int) async -> Bool
}

extension Shows {
    func fill(_ x: Int) async -> Bool { onMain() }
}

protocol Goes {
    nonisolated func go(_ x: Int) -> Bool
}
