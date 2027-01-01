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
    print(fitted(Badge(isNew: true)), fitted(Badge(isNew: false)))
    print(type(of: Badge(isNew: true).body))
    print(fitted(Dot()), type(of: Dot().body))
    print(fitted(Plate()), type(of: Plate().body))
    print(fitted(Buttons()))
    print(type(of: Buttons().body))
}

MainActor.assumeIsolated { run() }
