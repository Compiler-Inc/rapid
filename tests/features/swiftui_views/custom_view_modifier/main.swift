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
    print(fitted(Plaque(width: 50)))
    print(fitted(DoublePlaque()))
    print(fitted(Color.red.frame(width: 4, height: 4).framed(inset: 0, rule: 7)))
    print(String(describing: type(of: Plaque(width: 50).body)))
    print(String(describing: type(of: DoublePlaque().body)))
}

MainActor.assumeIsolated { run() }
