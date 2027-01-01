import Foundation

protocol Greetable {
    func greet(_ who: String) -> String
    var count: Int { get }
}

final class Greeter: NSObject, Greetable {
    @objc dynamic var count: Int

    init(count: Int) {
        self.count = count
        super.init()
    }

    @objc dynamic func greet(_ who: String) -> String {
        "hello \(who) #\(count)"
    }
}

protocol Labelable {
    func label() -> String
}

final class Tag: NSObject, Labelable {
    let text: String
    init(text: String) {
        self.text = text
        super.init()
    }
    @objc func label() -> String {
        "tag:\(text)"
    }
}

protocol Makeable {
    init()
}

extension NSObject: Makeable {}

func callGeneric<T: Greetable>(_ item: T, _ who: String) -> String {
    "\(item.greet(who)):\(item.count)"
}

func callExistential(_ item: any Greetable, _ who: String) -> String {
    "\(item.greet(who)):\(item.count)"
}

func callLabel<T: Labelable>(_ item: T) -> String {
    item.label()
}

func makeDefault<T: Makeable>(_ type: T.Type) -> T {
    type.init()
}
