import UIKit

final class Listener: ScreenDelegate {
    var heard = [String]()
    func screen(_ screen: Screen, chose name: String) { heard.append(name) }
}

final class Owner {
    var closed = 0
    let screen: Screen
    @MainActor init() {
        screen = Screen()
        screen.onClose = { [weak self] in self?.closed += 1 }
    }
    deinit { say("owner gone") }
}

@MainActor func useScreen() {
    let owner = Owner()
    var listener: Listener? = Listener()
    owner.screen.delegate = listener
    owner.screen.loadViewIfNeeded()
    owner.screen.tap()
    owner.screen.viewWillAppear(true)
    say("\(listener!.heard) \(owner.closed)")
    listener = nil
    owner.screen.tap()
    say("\(owner.screen.delegate == nil) \(owner.closed)")
}
