import Foundation
class FailInit: NSObject { @objc init?(n: Int) { if n < 0 { return nil } } }
