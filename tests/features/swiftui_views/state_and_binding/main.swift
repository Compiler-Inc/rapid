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
    let desk = Desk()
    let dial = Dial(value: desk.gain, step: 7)
    dial.turnUp()
    print(desk.channel.gain, dial.value, desk.writes)
    dial.turnDown(times: 3)
    print(desk.channel.gain, dial.value, desk.writes)
    print(fitted(dial))
    let member = Dial(value: desk.whole.gain, step: 100)
    member.turnUp()
    print(desk.channel.gain, desk.channel.title, desk.writes)
    desk.whole.title.wrappedValue = "bass"
    print(desk.channel.title, desk.channel.gain)
    print(Dial(value: .constant(9), step: 1).value)
    print(fitted(Mixer(step: 2)))
    print(String(describing: type(of: dial.body)))
}

MainActor.assumeIsolated { run() }
