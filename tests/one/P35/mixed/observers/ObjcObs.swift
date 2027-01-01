import Foundation
import QuartzCore
class ObjcObs: NSObject { @objc var a = 0 { willSet { say(newValue) } didSet { say(oldValue) } } }
