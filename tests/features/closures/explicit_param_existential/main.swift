protocol Def: AnyObject {
    var name: String? { get }
}

final class Item: Def {
    let name: String?
    init(_ name: String?) { self.name = name }
}

struct Filter<T> {
    static func make(_ filter: @escaping (T) -> Bool) -> (Any?) -> Any? {
        return { any in
            switch any {
            case let value as T:
                return filter(value)
            default:
                return nil
            }
        }
    }
}

final class Registry {
    var filters: [String: (Any?) -> Any?] = [:]
    func register<U>(_ name: String, filter: @escaping (U) -> Bool) {
        filters[name] = Filter.make(filter)
    }
}

let r = Registry()
r.register("empty", filter: { (t: Def) in t.name?.isEmpty ?? false })
let a = r.filters["empty"]!(Item("")) as! Bool
let b = r.filters["empty"]!(Item("ok")) as! Bool
let c = r.filters["empty"]!(Item(nil)) as! Bool
let d = r.filters["empty"]!(42) == nil
print(a, b, c, d)
