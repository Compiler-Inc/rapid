import QuartzCore
class Pane: CALayer { let tag2 = Tag("pane"); override init() { super.init() }; required init?(coder: NSCoder) { super.init(coder: coder) }
 convenience init(side: Int) { self.init(); frame = CGRect(x: 0, y: 0, width: side, height: side) }
 @objc convenience init(half: Int) { self.init(side: half / 2) }
 @objc convenience init?(maybe: Int) { if maybe < 0 { return nil }; self.init(); opacity = 0.5 } }
