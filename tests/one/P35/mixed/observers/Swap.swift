import Foundation
import QuartzCore
class Swapped: NSObject { @objc dynamic var a = 1 }
extension Swapped { @objc dynamic var more: Int { get { a } set { a = newValue } } }
