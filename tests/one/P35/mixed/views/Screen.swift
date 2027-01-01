import UIKit

@MainActor protocol ScreenDelegate: AnyObject {
    func screen(_ screen: Screen, chose name: String)
}

class Screen: UIViewController {
    weak var delegate: (any ScreenDelegate)?
    var onClose: (() -> Void)?
    private var taps = 0
    private lazy var button = UIButton(type: .system)

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .white
        view.addSubview(button)
        button.addTarget(self, action: #selector(tapped(_:)), for: .touchUpInside)
        say("loaded \(button.allTargets.count)")
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        say("appears \(animated)")
    }

    @objc func tapped(_ sender: UIButton) {
        taps += 1
        delegate?.screen(self, chose: "tap \(taps)")
        onClose?()
    }

    func tap() { perform(#selector(tapped(_:)), with: button) }

    deinit { say("screen gone") }
}
