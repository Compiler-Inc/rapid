import Foundation

class Maker: NSObject {
    @objc dynamic func newThing() -> NSObject { NSObject() }
    @objc dynamic func newestThing() -> NSObject { NSObject() }
    @objc dynamic var copyOfThing: NSObject { NSObject() }
}
