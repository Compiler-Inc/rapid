import SwiftUI
#if canImport(UIKit)
import UIKit
#else
import AppKit
#endif

// Top-level code belongs to the main actor in language mode 6 only.
@MainActor
func run() {
    #if canImport(UIKit)
    let size = UIHostingController(rootView: Clock(still: true)).sizeThatFits(in: CGSize(width: 5000, height: 5000))
    #else
    let size = NSHostingView(rootView: Clock(still: true)).fittingSize
    #endif
    print(Double(size.width), size.height > 40)
    let start = Date(timeIntervalSince1970: 120)
    print(dates(.periodic(from: start, by: 5), from: start))
    print(dates(.explicit([start, start + 1]), from: start))
}
run()
