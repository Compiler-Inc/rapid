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
func run() {
    let column = Column(cells: [
        Cell(title: "one", width: 14),
        Cell(title: "two", width: 92.5),
        Cell(title: "three", width: 60),
    ])
    print(Double(column.widest), column.titles)
    print(combined(FirstKey.self, [nil, 17, nil, -3]) ?? 0)
    print(combined(FirstKey.self, [nil]) == nil)
    var calls = 0
    var first: Int? = 5
    FirstKey.reduce(value: &first) {
        calls += 1
        return 6
    }
    print(first ?? 0, calls)
    print(fitted(column))
    print(String(describing: type(of: column.cells[0].body)))
}

MainActor.assumeIsolated { run() }
