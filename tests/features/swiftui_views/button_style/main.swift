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
    var saves = 0
    var undos = 10
    let bar = ActionBar(onSave: { saves += 1 }, onUndo: { undos -= 3 })
    bar.onSave()
    bar.onUndo()
    bar.onUndo()
    print(saves, undos)
    let style = ChipStyle(height: 22, wide: true)
    print(style.shade(pressed: true), style.shade(pressed: false), ChipStyle(height: 1).shade(pressed: false))
    print(fitted(bar))
    print(fitted(Button(action: {}) { Color.blue }.buttonStyle(style)))
    print(String(describing: type(of: bar.body)))
}

MainActor.assumeIsolated { run() }
