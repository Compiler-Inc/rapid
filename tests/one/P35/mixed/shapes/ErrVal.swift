import Foundation
class ErrVal: NSObject { @objc func f(_ n: Int) throws -> String { if n < 0 { throw NSError(domain: "d", code: n) }; return "ok" } }
