import Foundation
@objc(Nice) class N: NSObject { class In: NSObject {} }
extension N { @objc func a() {} }
extension N.In { @objc func b() {} }
extension N.In { @objc func b2() {} }
@objc(First) extension N { func c() {} }
extension N { @objc private func d() {} }
extension N { @objc static var s: Int { get { 1 } set {} } }
private extension N { @objc func e() {} }
extension NSObject { @objc func f() {}; @objc var g: NSObject { self } }
extension NSString { @objc convenience init(x: Int) { self.init() } }
class Sw {}
extension Sw { @objc func h() {} ; @objc static func i() {} }
actor Ac {}
extension Ac { @objc nonisolated func j() {} }
@objc protocol P { func k(); @objc optional func l() }
extension N: P { func k() {} }
extension Sw: P { func k() {}; func l() {} }
@nonobjc extension N { func m() {} }
extension N { @nonobjc func n() {}; @objc func o() {} }
