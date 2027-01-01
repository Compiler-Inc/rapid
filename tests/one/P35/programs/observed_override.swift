import Foundation
class A: NSObject { @objc var value: Int = 0 }
class B: A { override var value: Int { didSet {} } }
