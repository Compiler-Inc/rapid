import Foundation

func useNames() {
    let maker = Maker()
    weak var new: NSObject?
    weak var newest: NSObject?
    weak var copy: NSObject?
    autoreleasepool {
        let a = maker.newThing(), b = maker.newestThing(), c = maker.copyOfThing
        new = a
        newest = b
        copy = c
        say("\(new != nil) \(newest != nil) \(copy != nil)")
    }
    say("\(new == nil) \(newest == nil) \(copy == nil)")
}
