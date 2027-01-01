import Foundation
class K: NSObject {}
extension K { override func isEqual(_ o: Any?) -> Bool { false } }
