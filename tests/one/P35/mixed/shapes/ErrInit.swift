import Foundation
class ErrInit: NSObject { @objc init(t: Int) throws { if t < 0 { throw NSError(domain: "d", code: t) } } }
