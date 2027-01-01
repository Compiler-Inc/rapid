import Foundation
class Err: NSObject { @objc func f(_ n: Int) throws { if n < 0 { throw NSError(domain: "d", code: n) } } }
