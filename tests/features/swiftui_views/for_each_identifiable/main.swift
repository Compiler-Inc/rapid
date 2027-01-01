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
    var list = LaneList(lanes: [
        Lane(id: 31, name: "north", length: 120),
        Lane(id: -8, name: "south", length: 300, hidden: true),
        Lane(id: 12, name: "east", length: 75.5),
    ])
    print(list.names, fitted(list))
    list.lanes[1].hidden = false
    print(list.names, fitted(list))
    list.lanes.removeAll()
    print(list.names.isEmpty, list.visible.count)
    print(fitted(Ruler(marks: 6)))
    print(String(describing: type(of: list.body)))
    print(String(describing: type(of: Ruler(marks: 2).body)))
}

MainActor.assumeIsolated { run() }
