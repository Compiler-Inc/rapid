import Combine
import SwiftUI
#if canImport(UIKit)
import UIKit
#else
import AppKit
#endif

@MainActor
func fitted<V: View>(_ view: V) -> String {
    #if canImport(UIKit)
    let size = UIHostingController(rootView: view).sizeThatFits(in: CGSize(width: 5000, height: 5000))
    #else
    let size = NSHostingView(rootView: view).fittingSize
    #endif
    return "\(Double(size.width)) x \(Double(size.height))"
}

// Top-level code belongs to the main actor in language mode 6 only.
@MainActor
func run() throws {
    let store = TaskStore()
    var changes = 0
    let subscription = store.objectWillChange.sink { changes += 1 }
    try store.load(#"[{"id":4,"title":"paint","effort":"small","done":false},{"id":9,"title":"build","effort":"very_large","done":true,"due_at":1700000000}]"#)
    let board = BoardView(store: store)
    print(board.header, fitted(board))
    store.add("sweep", effort: .medium, due: Date(timeIntervalSince1970: 86_400))
    store.toggle(9)
    store.toggle(1000)
    print(board.header, fitted(board))
    board.rows[0].onToggle(4)
    store.showsDone = false
    print(board.header, board.rows.map { $0.task.title }, fitted(board))
    print(try store.save())
    print(changes)
    subscription.cancel()
    do {
        try store.load(#"[{"id":1,"title":"x","effort":"huge","done":false}]"#)
    } catch {
        print("load failed", error is DecodingError, store.tasks.count)
    }
}

try MainActor.assumeIsolated { try run() }
