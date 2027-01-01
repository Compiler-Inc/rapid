import UIKit
class V1: UIView {}
class V2: UIView {
  let label = UILabel()
  var n = 0
  override init(frame: CGRect) { super.init(frame: frame); addSubview(label) }
  required init?(coder: NSCoder) { fatalError("no") }
  override func layoutSubviews() { super.layoutSubviews() }
  override class var layerClass: AnyClass { CALayer.self }
  override var intrinsicContentSize: CGSize { .zero }
}
class VC: UIViewController, UITableViewDataSource, UITableViewDelegate {
  @IBOutlet weak var out: UILabel!
  @IBOutlet var outs: [UILabel]!
  @IBInspectable var insp: Int = 0
  @IBOutlet var strong: UILabel?
  var x = 0
  override func viewDidLoad() { super.viewDidLoad() }
  func tableView(_ t: UITableView, numberOfRowsInSection s: Int) -> Int { 0 }
  func tableView(_ t: UITableView, cellForRowAt i: IndexPath) -> UITableViewCell { UITableViewCell() }
  func tableView(_ t: UITableView, didSelectRowAt i: IndexPath) {}
  @IBAction func tap(_ s: UIButton) {}
  @IBSegueAction func seg(_ c: NSCoder) -> UIViewController? { nil }
}
class Op: Operation { var q = 0; override func main() {} }
class Th: Thread { var q = 0 }
class Fm: Formatter { var q = 0 }
class Cell: UITableViewCell { var q = 0 }
final class App: UIResponder, UIApplicationDelegate {
  var window: UIWindow?
  func application(_ a: UIApplication, didFinishLaunchingWithOptions o: [UIApplication.LaunchOptionsKey: Any]?) -> Bool { true }
}
