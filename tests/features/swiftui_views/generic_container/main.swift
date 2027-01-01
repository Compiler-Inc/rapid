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
    let single = singleCard(side: 2.5)
    print(single.title, single.contentName, Double(single.inset))
    let pair = Card(title: "pair") {
        Color.red.frame(width: 9, height: 9)
        Color.red.frame(width: 30, height: 4)
    }
    print(pair.title, Double(pair.inset), fitted(pair))
    print(pair.contentName)
    print(fitted(Dashboard(wide: false)))
    print(fitted(Dashboard(wide: true)))
    print(String(describing: type(of: Dashboard(wide: true).body)))
}

MainActor.assumeIsolated { run() }
