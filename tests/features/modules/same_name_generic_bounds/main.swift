import First
import Second

private protocol Convert {
    associatedtype Out
    func convert() -> Out
}

extension Second.NS.Item: Convert {
    fileprivate func convert() -> First.NS.Item {
        First.NS.Item("f:" + name)
    }
}

private extension Second.Ref.Inner {
    func convert<U>() -> First.Ref<U>.Inner {
        switch self {
        case .named(let s):
            return .named("i:" + s)
        }
    }
}

private extension Second.Ref {
    func convert<U>() -> First.Ref<U> {
        switch self {
        case .id(let s):
            return .id("r:" + s)
        }
    }
}

extension Second.StrFormat: Convert {
    fileprivate func convert() -> First.StrFormat {
        First.StrFormat("sf:" + tag)
    }
}

extension Second.Schema.Core: Convert where F: First.FormatProto {
    fileprivate func convert() -> First.Schema.Core<F> {
        First.Schema.Core<F>(format: format)
    }
}

extension Second.Schema.Core where F == Second.StrFormat {
    fileprivate func convert() -> First.Schema.Core<First.StrFormat> {
        First.Schema.Core<First.StrFormat>(format: format.convert())
    }
}

private func mapRef<T, U>(_ ref: Second.Ref<T>) -> First.Ref<U> where T: Convert, T.Out == U {
    ref.convert()
}

private func mapItemMap(_ m: Second.NS.ItemMap) -> First.NS.ItemMap {
    m.mapValues { (item: Second.NS.Item) in item.convert() }
}

private func mapInner(_ inner: Second.Ref<Second.NS.Item>.Inner) -> First.Ref<First.NS.Item>.Inner {
    inner.convert()
}

private func mapReq(_ req: Second.NS.Req) -> First.NS.Req {
    var out = First.NS.Req()
    for (k, v) in req {
        out[k.convert()] = v
    }
    return out
}

let itemMap: Second.NS.ItemMap = ["a": Second.NS.Item("one")]
let mappedItems = mapItemMap(itemMap)
print(mappedItems["a"]?.name ?? "nil")

let ref: Second.Ref<Second.NS.Item> = .id("x")
let mappedRef: First.Ref<First.NS.Item> = mapRef(ref)
if case .id(let s) = mappedRef { print(s) }

let inner: Second.Ref<Second.NS.Item>.Inner = .named("n")
let mappedInner = mapInner(inner)
if case .named(let s) = mappedInner { print(s) }

let req: Second.NS.Req = [.id("q"): ["scope"]]
let mappedReq = mapReq(req)
print(mappedReq[.id("r:q")] ?? [])

let core = Second.Schema.Core(format: Second.StrFormat("date"))
print(core.convert().format.tag)
