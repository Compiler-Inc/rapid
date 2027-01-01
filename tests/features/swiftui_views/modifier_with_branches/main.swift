import SwiftUI

@MainActor
func run() {
    print(Swap.Body.self)
    print(Beside.Body.self)
    print(Written.Body.self)
    print(Returned.Body.self)
    print(type(of: Tile().modifier(Swap(on: true))))
    print(NSHostingView(rootView: HStack { Tile().modifier(Beside()) }).fittingSize.width > 0)
    print(NSHostingView(rootView: Tile().frame(width: 7, height: 3).modifier(Swap(on: false))).fittingSize)
    print(NSHostingView(rootView: Tile().frame(width: 7, height: 3).modifier(Written(step: 0))).fittingSize)
    print(NSHostingView(rootView: Tile().frame(width: 7, height: 3).modifier(Written(step: 2))).fittingSize)
}

MainActor.assumeIsolated { run() }
