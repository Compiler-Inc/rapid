import UIKit
@MainActor class M1: NSObject { @objc func a() {}; @objc var v: Int = 0; @objc nonisolated func n() {}; override init() { super.init() } ; @objc static func st() {} }
class VC: UIViewController { var q = 0; override func viewDidLoad() { super.viewDidLoad() }; @objc func tap() {}; deinit { print("x") } }
class NN: NSObject { @objc func a() {} }
