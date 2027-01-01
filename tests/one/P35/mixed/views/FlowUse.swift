import UIKit

@MainActor func useFlow() {
    let flow = Flow(rootViewController: UIViewController())
    flow.pushViewController(UIViewController(), animated: false)
    say("\(flow.pushes) \(flow.viewControllers.count) \(flow.preferredStatusBarStyle == .lightContent)")
}
