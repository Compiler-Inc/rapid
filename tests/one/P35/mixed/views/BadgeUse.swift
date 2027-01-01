import UIKit

@MainActor func useBadge() {
    let badge = Badge(frame: CGRect(x: 0, y: 0, width: 50, height: 30))
    badge.count = 3
    badge.count += 2
    badge.layoutIfNeeded()
    badge.isHidden = true
    say("\(badge.mark.tag) \(badge.subviews.count)")
    say("\(badge.intrinsicContentSize.width) \(badge.sizeThatFits(CGSize(width: 8, height: 1)).width)")
    badge.frame.size.width += 10
    say("\(badge.bounds.width)")
}
