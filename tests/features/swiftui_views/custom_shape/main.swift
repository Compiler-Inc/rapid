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

func show(_ rect: CGRect) {
    print(Double(rect.minX), Double(rect.minY), Double(rect.width), Double(rect.height))
}

// Top-level code belongs to the main actor in language mode 6 only.
@MainActor
func run() {
    show(bounds(of: Wedge(tip: 0.25), width: 80, height: 40))
    show(bounds(of: Stairs(steps: 4), width: 80, height: 40))
    show(bounds(of: Stairs(steps: 2).inset(by: 4), width: 80, height: 40))
    let wedge = Wedge(tip: 0).path(in: CGRect(x: 0, y: 0, width: 100, height: 100))
    print(wedge.contains(CGPoint(x: 20, y: 60)), wedge.contains(CGPoint(x: 80, y: 20)))
    print(Wedge(tip: 1).path(in: .zero).isEmpty, Stairs(steps: 0).path(in: .zero).isEmpty)
    print(fitted(Sign(steps: 5)))
    print(String(describing: type(of: Sign(steps: 5).body)))
}

MainActor.assumeIsolated { run() }
