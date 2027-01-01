import AppKit

open class Flow<Root>: NSViewController {
    public let root: Root
    public private(set) var steps: [String] = []
    private var secret = 1

    public init(root: Root) {
        self.root = root
        super.init(nibName: nil, bundle: nil)
    }

    @available(*, unavailable)
    public required init?(coder: NSCoder) { fatalError("no archive") }

    open override func loadView() {
        view = NSView(frame: .zero)
        note("load")
    }

    open override func viewDidLoad() {
        super.viewDidLoad()
        note("did load \(secret)")
    }

    open func push(_ step: String) { note(step) }
    private func note(_ step: String) { steps.append(step); secret += 1 }
}
