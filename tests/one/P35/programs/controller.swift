import UIKit
class S4: UIViewController { var v: Int = 1; override func viewDidLoad() { super.viewDidLoad(); v = 2 } }
class S6: S4 { let k: Int = 1; override func viewDidLoad() { super.viewDidLoad(); v = 3 } }
