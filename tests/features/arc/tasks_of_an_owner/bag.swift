import Foundation
import os

public final class Errands: Sendable {
    private let open = OSAllocatedUnfairLock<[UUID: Task<Void, Never>]>(initialState: [:])

    public init() {}

    deinit {
        stopAll()
    }

    public func start(_ errand: @escaping @MainActor () async -> Void) {
        let id = UUID()
        let task = Task { @MainActor [weak self] in
            await errand()
            self?.open.withLock { $0[id] = nil }
        }
        open.withLock { $0[id] = task }
    }

    public func stopAll() {
        let all = open.withLock { now in
            let all = Array(now.values)
            now.removeAll()
            return all
        }
        for one in all {
            one.cancel()
        }
    }

    public var isIdle: Bool {
        open.withLock { $0.isEmpty }
    }
}
