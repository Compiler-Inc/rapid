import Foundation

final class Token: NSObject, NSCopying {
    var label: String
    var copied: Bool

    init(_ label: String, copied: Bool = false) {
        self.label = label
        self.copied = copied
    }

    func copy(with zone: NSZone? = nil) -> Any {
        return Token(label, copied: true)
    }
}

class Holder: NSObject {
    @NSCopying var text: NSString = "start" {
        willSet { print("will", newValue) }
        didSet { print("did", oldValue, text) }
    }
    @NSCopying var opt: NSString? = nil
    @NSCopying var arr: NSArray = []
    @NSCopying var tok: Token = Token("init")

    func setAll(_ t: NSString, _ o: NSString?, _ a: NSArray, _ k: Token) {
        self.text = t
        self.opt = o
        self.arr = a
        self.tok = k
    }
}

final class FinalObserved: NSObject {
    @NSCopying var text: NSString = "start" { didSet {} }

    func setText(_ t: NSString) {
        self.text = t
    }
}

final class FinalHolder: NSObject {
    @NSCopying var text: NSString
    @NSCopying var opt: NSString?
    @NSCopying var tok: Token

    init(text: NSString, opt: NSString?, tok: Token) {
        self.text = text
        self.opt = opt
        self.tok = tok
        super.init()
    }

    func setAll(_ t: NSString, _ o: NSString?, _ k: Token) {
        self.text = t
        self.opt = o
        self.tok = k
    }
}
