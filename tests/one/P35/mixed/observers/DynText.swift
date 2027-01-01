import Foundation
import QuartzCore
class DynText: NSObject { @objc dynamic var a = 0 { didSet { say("did \(oldValue)") } } }
