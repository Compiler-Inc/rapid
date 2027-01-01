import Foundation

struct Callout: Sendable {
    let isFirst: Bool
    let calledAt: Date
    let complete: @Sendable () -> Void
}

extension Reader {
    @MainActor
    static func isInFront() -> Bool { Names.shared.current == nil }

    func observe(_ kinds: [String]) async {
        await Source().observe(kinds) { [weak self] callout in
            await self?.wake(callout)
        }
    }

    func wake(_ callout: Callout) async {
        if callout.isFirst, await Self.isInFront() {
            callout.complete()
            return
        }
        let deadline = callout.calledAt.addingTimeInterval(Self.budget)
        let run = Task {
            await sync()
        }
        _ = await run.value
        callout.complete()
        print("woken", deadline > callout.calledAt)
    }

    func anchors(_ kinds: [String]) async -> [String: Int?] {
        let base = kinds.count
        let anchors = await withTaskGroup(of: (String, Int?).self) { group in
            for kind in kinds {
                group.addTask {
                    do {
                        return (kind, try Self.size(kind) + base)
                    } catch {
                        let reason = error.localizedDescription
                        print("no size", reason.isEmpty)
                        return (kind, nil)
                    }
                }
            }
            var taken: [(String, Int?)] = []
            for await anchor in group {
                taken.append(anchor)
            }
            return taken
        }
        var found: [String: Int?] = [:]
        for (kind, anchor) in anchors {
            if let anchor {
                found[kind] = anchor
            }
        }
        return found
    }

    private static func size(_ kind: String) throws -> Int {
        guard !kind.isEmpty else { throw CancellationError() }
        return kind.count
    }

    func deliver(_ kinds: [String]?) async {
        let source = Source()
        await Task { @concurrent [source] in
            if let kinds {
                await source.enable(kinds)
            } else {
                await source.disable()
            }
        }.value
    }
}

struct Source: Sendable {
    func observe(_ kinds: [String], onCallout: @escaping @Sendable (Callout) async -> Void) async {
        for (number, kind) in kinds.enumerated() {
            await onCallout(Callout(isFirst: number == 0, calledAt: .now) { print("complete", kind) })
        }
    }
    func enable(_ kinds: [String]) async { print("enable", kinds) }
    func disable() async { print("disable") }
}
