import Foundation

enum Outcome: Sendable, Equatable { case done, signedOut, otherUser, stopped }

struct Run {
    let library: any Library
    let uploader: any Uploading
    let now: Date
    static let atOnce = 2

    enum Step {
        case sent
        case skipped
        case stop(Outcome)
    }

    private enum Window {
        case sent(uploaded: Bool)
        case skipped
        case stop(Outcome)
    }

    func all(_ kinds: [String], drained: inout Set<String>) async -> Outcome? {
        for kind in kinds where !kind.isEmpty {
            let step = await one(kind, drained: &drained)
            if case .stop(let outcome) = step {
                return outcome
            }
        }
        return nil
    }

    func one(_ kind: String, drained: inout Set<String>) async -> Step {
        switch await window(kind, from: 0, to: 9) {
        case .sent(let uploaded):
            if uploaded { drained.insert(kind) }
            return .sent
        case .skipped:
            return .skipped
        case .stop(let outcome):
            return .stop(outcome)
        }
    }

    private func window(_ kind: String, from start: Int, to end: Int) async -> Window {
        let items: [Batch.Item]
        do {
            items = try await library.items(of: kind, from: start, to: end)
        } catch is Locked, is CancellationError {
            return .stop(.stopped)
        } catch {
            print("failed", error.localizedDescription.isEmpty)
            return .skipped
        }
        guard !items.isEmpty else {
            return .sent(uploaded: false)
        }
        switch await pages(of: items, kind: kind) {
        case .sent: return .sent(uploaded: true)
        case .skipped: return .skipped
        case .stop(let outcome): return .stop(outcome)
        }
    }

    private func pages(of items: [Batch.Item], kind: String) async -> Step {
        let limit = max(1, 3)
        var starts = stride(from: 0, to: items.count, by: limit).makeIterator()
        return await withTaskGroup(of: Step.self) { group in
            var waiting = 0
            while waiting < Self.atOnce, let start = starts.next() {
                let page = Array(items[start..<min(start + limit, items.count)])
                group.addTask {
                    await send(page, deleted: [], of: kind)
                }
                waiting += 1
            }
            for await step in group {
                guard case .sent = step else {
                    group.cancelAll()
                    return step
                }
                if let start = starts.next() {
                    let page = Array(items[start..<min(start + limit, items.count)])
                    group.addTask {
                        await send(page, deleted: [], of: kind)
                    }
                }
            }
            return .sent
        }
    }

    func send(_ added: [Batch.Item], deleted: [String], of kind: String) async -> Step {
        let content = Batch.Content.items(type: kind, added: added, deleted: deleted)
        let answer = await uploader.send(Batch(owner: "o", content: content))
        switch answer {
        case .saved:
            return .sent
        case .tooLarge, .rejected:
            guard added.count > 1 else {
                return .skipped
            }
            let middle = added.count / 2
            let older = await send(Array(added[..<middle]), deleted: [], of: kind)
            if case .stop = older {
                return older
            }
            let newer = await send(Array(added[middle...]), deleted: deleted, of: kind)
            if case .sent = older, case .sent = newer {
                return .sent
            }
            return .skipped
        default:
            return step(after: answer)
        }
    }

    func halves(_ numbers: [Int]) async -> Step {
        await both(of: numbers) { half in
            await sendDays(half)
        }
    }

    private func sendDays(_ numbers: [Int]) async -> Step {
        step(after: await uploader.send(Batch(owner: "o", content: .days(numbers))))
    }

    private func both(of numbers: [Int], send: ([Int]) async -> Step) async -> Step {
        let middle = numbers.count / 2
        let newer = await send(Array(numbers[..<middle]))
        if case .stop = newer {
            return newer
        }
        return await send(Array(numbers[middle...]))
    }

    private func step(after answer: Answer) -> Step {
        switch answer {
        case .saved: return .sent
        case .tooLarge, .rejected: return .skipped
        case .signedOut: return .stop(.signedOut)
        case .otherUser: return write({ print("other") }) ? .stop(.otherUser) : .stop(.stopped)
        case .later: return .stop(.stopped)
        }
    }

    func write(_ change: () -> Void) -> Bool {
        change()
        return true
    }
}
