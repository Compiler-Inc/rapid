import Foundation

@MainActor var panels = 0

@MainActor final class Panel: NSObject {
    let name: String
    init(name: String) {
        self.name = name
        super.init()
        panels += 1
    }
    isolated deinit {
        panels -= 1
        print("closed", name, panels, Thread.isMainThread)
    }
}
