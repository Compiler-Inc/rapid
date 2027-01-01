import Foundation
extension C { @objc convenience init(e: Int) { self.init(n: e * 2) }; @objc convenience init(f: Int) { self.init(e: f) } }
extension C { convenience init(swift: Int) { self.init(e: swift) } }
