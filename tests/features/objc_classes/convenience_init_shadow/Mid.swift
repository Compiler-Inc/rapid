import Foundation

class Mid: Base {
    let chars: CharacterSet?
    init(chars: CharacterSet?) {
        self.chars = chars
        super.init()
    }
    override convenience init() {
        self.init(chars: nil)
    }
}
