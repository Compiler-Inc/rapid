import Foundation
class Copy: NSObject { @NSCopying var s: NSString = "a"; @objc unowned let o: NSObject; @objc unowned(unsafe) var u: NSObject; @objc lazy var z = 5; init(o: NSObject) { self.o = o; u = o } }
