import Foundation
import QuartzCore
class OverName: CALayer { override var name: String? { didSet { say(oldValue ?? "nil") } } }
