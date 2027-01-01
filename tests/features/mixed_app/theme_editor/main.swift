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
func run() throws {
    let model = ThemeModel()
    let editor = ThemeEditor(model: model)
    print(fitted(editor))
    editor.control.nudge(2.5)
    print(model.theme.spacing, fitted(editor))
    editor.control.nudge(-100)
    print(model.theme.spacing, fitted(editor))
    try model.change { $0.bars = [80, 25, 7] }
    try model.change { theme in
        theme.name = "sharp"
        theme.corner = .cut(3)
        theme.spacing = 1
    }
    print(model.theme.name, model.undoCount, fitted(editor))
    let cut = CutRectangle(corner: model.theme.corner).path(in: CGRect(x: 0, y: 0, width: 20, height: 10))
    print(cut.contains(CGPoint(x: 0.5, y: 0.5)), cut.contains(CGPoint(x: 19.5, y: 9.5)))
    print(try model.undo(), model.theme.name, model.theme.corner == .square, model.theme.bars)
    print(try model.undo(), model.theme.bars, try model.undo(), model.undoCount)
    print(fitted(ThemedStack { Color.red.frame(width: 3, height: 3) }))
}

try MainActor.assumeIsolated { try run() }
