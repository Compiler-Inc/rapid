import AppKit
final class Sheet: NSViewController {
    @IBOutlet var button: NSButton!
    @IBOutlet weak var label: NSTextField?
    @IBInspectable var size: Int = 3
    var hits = 0
    override func loadView() {
        view = NSView(frame: .zero)
        button = NSButton(title: "go", target: self, action: #selector(press(_:)))
        view.addSubview(button)
    }
    override func viewDidLoad() { super.viewDidLoad(); hits += 100 }
    @IBAction func press(_ sender: NSButton) { hits += 1; print(sender.title) }
    @IBAction func bare(_ sender: Any?) { hits += 10 }
}
@MainActor func go() {
    let s = Sheet()
    _ = s.view
    s.button.performClick(nil)
    NSApplication.shared.sendAction(#selector(Sheet.bare(_:)), to: s, from: nil)
    print(s.hits, s.size, s.label == nil, s.children.count)
}
@MainActor func run() { go() }
