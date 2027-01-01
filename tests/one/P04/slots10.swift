import Foundation
class A: NSObject { @objc func a() {}; @objc dynamic func b() {}; func c() {}; @objc var v = 1; @objc dynamic var w = 1; override init() {}; @objc init(x: Int) {} ; @nonobjc func n() {} }
class B: A { override func a() {}; override func b() {}; override func c() {}; override var v: Int { didSet {} }; override var w: Int { get { 1 } set {} } }
@objcMembers class C: NSObject { func a() {}; var v = 1; final func f() {}; static func s() {}; class func k() {} }
extension C { @objc func e() {}; func plain() {} }
class D: C { override func e() {}; override class func k() {}; override var description: String { "" } }
final class E: C { override func a() {}; func own() {}; var z = 1 }
class F { private func p() {}; fileprivate var q = 1; final var r = 1; lazy var l = 1; static var s = 1; class var t: Int { 1 }; weak var u: F?; unowned var y: F; init(y: F) { self.y = y }; required init(z: F) { y = z }; convenience init() { fatalError() }; deinit {}; subscript(x: Int) -> Int { get { 1 } set {} }; subscript(s: String) -> Int { 1 } }
class G: F { override subscript(x: Int) -> Int { get { 1 } set {} }; required init(z: F) { super.init(z: z) } }
