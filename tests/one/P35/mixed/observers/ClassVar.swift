import Foundation
import QuartzCore
class ClassVar: NSObject { nonisolated(unsafe) static var number = 3; @objc dynamic class var level: Int { get { number } set { number = newValue } } }
