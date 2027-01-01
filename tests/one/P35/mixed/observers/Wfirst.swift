import Foundation
import QuartzCore
class Plain { var a = 0 { willSet { say(newValue) } didSet { say(oldValue) } } }
