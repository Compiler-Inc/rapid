import Foundation
import QuartzCore
class Subs: NSObject { @objc dynamic subscript(i: Int) -> Int { get { i } set { say(newValue + i) } } }
