import AppKit

final class Sheet: NSViewController {
    var clicks = 0
    private let button = NSButton()

    override func loadView() {
        let pane = Pane(frame: NSRect(x: 0, y: 0, width: 30, height: 20))
        button.target = self
        button.action = #selector(clicked(_:))
        pane.addSubview(button)
        view = pane
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        say("loaded \(view.isFlipped)")
    }

    @objc private func clicked(_ sender: Any?) { clicks += 1 }

    func click() { NSApplication.shared.sendAction(button.action!, to: button.target, from: button) }

    deinit { say("sheet gone") }
}
