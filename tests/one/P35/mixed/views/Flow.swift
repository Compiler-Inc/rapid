import UIKit

final class Flow: UINavigationController {
    private(set) var pushes = 0

    override func pushViewController(_ controller: UIViewController, animated: Bool) {
        pushes += 1
        super.pushViewController(controller, animated: animated)
    }

    override var preferredStatusBarStyle: UIStatusBarStyle { .lightContent }
}
