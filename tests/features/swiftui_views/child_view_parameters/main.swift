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
    let small = Palette(scale: 1)
    let large = Palette(scale: 4)
    print(small.captions, large.captions)
    print(small.first.area, large.first.area, large.second.area)
    print(fitted(small))
    print(fitted(large))
    print(fitted(Swatch(id: 3, width: 77, height: 5)))
    print(String(describing: type(of: small.body)))
}

MainActor.assumeIsolated { run() }
