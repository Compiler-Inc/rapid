import Foundation
import QuartzCore
class OverGet: DynBase { override var a: Int { get { super.a + 1 } set { super.a = newValue * 2 } } }
