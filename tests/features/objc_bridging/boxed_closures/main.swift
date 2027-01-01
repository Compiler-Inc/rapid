import Foundation

enum Handler: Equatable {
    case perform((Int, String) -> String?)
    case empty

    static func == (a: Handler, b: Handler) -> Bool {
        switch (a, b) {
        case let (.perform(x), .perform(y)):
            return x as AnyObject === y as AnyObject
        case (.empty, .empty): return true
        default: return false
        }
    }
}

func boxed(_ amount: Int) -> AnyObject {
    let next = { (value: Int) in value + amount }
    return next as AnyObject
}

let call = Handler.perform { n, text in String(n) + text }
print(call == call, call == .empty, Handler.empty == .empty)
let object = boxed(5)
print(object === object)
if let f = object as? (Int) -> Int {
    print(f(37))
}
