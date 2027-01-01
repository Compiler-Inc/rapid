import Foundation
import QuartzCore
class DynObs: NSObject { @objc dynamic var a = 0 { willSet { say(newValue) } didSet { say(oldValue) } } }
