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
    let greeting = Greeting(name: "noor", unread: 0)
    print(greeting.line)
    print(String(describing: type(of: greeting.body)))
    let inbox = Inbox(owner: "sam", counts: [12, 30, -2])
    print(inbox.total, inbox.greeting.line)
    print(String(describing: type(of: inbox.body)))
    print(fitted(Bars()))
}

MainActor.assumeIsolated { run() }
