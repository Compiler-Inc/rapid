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
    var values = EnvironmentValues()
    print(Double(values.gap), values.density.rows, values.density.label)
    values.gap = 12.5
    values.density = Density(rows: 9, label: "tight")
    print(Double(values.gap), values.density.rows, values.density.label)
    print(fitted(Blocks(width: 20)))
    print(fitted(Blocks(width: 20).environment(\.gap, 16)))
    print(fitted(Page()))
    print(fitted(Page().density(rows: 5, label: "tall")))
    print(fitted(Page().density(rows: 3, label: "mid").environment(\.gap, 0)))
}

MainActor.assumeIsolated { run() }
