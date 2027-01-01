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
    print(String(describing: type(of: Tile(side: 40, dimmed: true).body)))
    print(String(describing: type(of: Badge(title: "new").body)))
    print(fitted(Tile(side: 40, dimmed: true)))
    print(fitted(TilePair(side: 30)))
    print(fitted(TilePair(side: 200)))
}

MainActor.assumeIsolated { run() }
