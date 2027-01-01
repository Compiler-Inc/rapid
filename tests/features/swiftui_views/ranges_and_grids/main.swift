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
    print(fitted(Bars(count: 0)), fitted(Bars(count: 4)))
    print(type(of: Bars(count: 1).body))
    print(fitted(Tiles()))
    print(type(of: Tiles().body))
    let items = [GridItem(.flexible()), GridItem(.adaptive(minimum: 3)), GridItem(.flexible(maximum: 9)), GridItem()]
    print(items.map(described))
}

MainActor.assumeIsolated { run() }
