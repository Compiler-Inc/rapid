import Foundation

final class Receiver: NSObject {
    @objc(refreshNow) func refresh() {}

    func refresh(after action: (() -> Void)? = nil) {
        action?()
    }

    override init() {
        super.init()
        let actions: [(Int, Selector)] = [
            (1, #selector(refresh)),
            (2, #selector(self.refresh)),
            (3, #selector(Receiver.refresh))
        ]
        for (index, action) in actions {
            print(index, NSStringFromSelector(action), responds(to: action))
        }
    }
}

_ = Receiver()
