import Foundation
class K: NSObject { @objc func inClass() {} }
extension K { @objc func e1() {}; func notObjc() {}; @objc var ev: Int { get { 1 } set {} }; @objc static func es() {}; @objc static var esv: Int { 3 }; @objc convenience init(ec: Int) { self.init() } }
extension K { @objc func e2() {} }
extension K: NSCopying { func copy(with zone: NSZone? = nil) -> Any { self } }
extension K { override func isEqual(_ o: Any?) -> Bool { false } ; @objc dynamic func dynm() {} }
@objc(Nm) extension K { func named() {} }
@objc extension K { func allObjc() {} ; private func pv() {} }
extension UserDefaults { @objc dynamic var kk: Int { 3 } }
extension UserDefaults { @objc func k2() {} }
extension Bundle: @retroactive Identifiable { public var id: Int { 0 } }
extension K { func onlySwift() {} }
