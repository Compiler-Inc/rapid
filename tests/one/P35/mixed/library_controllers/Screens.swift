import AppKit
import Kit

final class Names: Flow<[String]> {
    var shown = 0
    let title2 = "names"
    override func viewDidLoad() {
        super.viewDidLoad()
        shown = root.count
        push("own")
    }
    override func push(_ step: String) { super.push(step.uppercased()) }
}

class Pairs<Element>: Flow<(Element, Element)> {
    var swapped: Element?
    func swap() { swapped = root.1; push("swap") }
}

final class Button: Panel {
    var label = ""
    override func setUp() { super.setUp(); label = "set" }
    override func tapped(_ sender: Any?) { super.tapped(sender); label += "!" }
    override var isFlipped: Bool { true }
}

final class Plain: Panel {}

final class OwnFeed: Feed {
    override func cache(_ cache: NSCache<AnyObject, AnyObject>, willEvictObject obj: Any) {
        super.cache(cache, willEvictObject: obj)
        seen.append("own")
    }
    override var description: String { "own " + super.description }
}
