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
    print(fitted(StatusLight(ready: true)))
    print(fitted(StatusLight(ready: false)))
    print(fitted(PhaseBar(phase: .idle)))
    print(fitted(PhaseBar(phase: .busy(progress: 0.75))))
    print(fitted(PhaseBar(phase: .failed(code: 44))))
    print(fitted(StatusPanel(ready: true, phase: .busy(progress: 0.5), extra: nil)))
    print(fitted(StatusPanel(ready: false, phase: .failed(code: 3), extra: 200)))
    print(String(describing: type(of: StatusLight(ready: true).body)))
    print(String(describing: type(of: StatusPanel(ready: true, phase: .idle, extra: nil).body)))
}

MainActor.assumeIsolated { run() }
