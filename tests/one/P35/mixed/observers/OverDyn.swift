import Foundation
import QuartzCore
class OverDyn: DynBase { override var a: Int { didSet { say(oldValue); say(a) } } ; override var b: Int { didSet { say(oldValue) } } }
