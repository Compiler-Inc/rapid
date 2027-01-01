import Foundation
import QuartzCore
class WeakDyn: NSObject { @objc dynamic weak var friend: WeakDyn?; @objc weak var other: WeakDyn? }
func weak(_ a: WeakDyn, _ b: WeakDyn) { a.friend = b; say(a.friend === b ? 1 : 0); a.other = b; say(a.other === b ? 1 : 0) }
