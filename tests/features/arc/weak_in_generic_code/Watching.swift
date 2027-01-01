protocol Counter: AnyObject {
    var count: Int { get }
}

extension Counter {
    func weakly() -> () -> Int { { [weak self] in self?.count ?? -1 } }
    func unownedly() -> () -> Int { { [unowned self] in self.count } }
}

func whileAlive<Object: AnyObject>(_ object: Object, _ body: @escaping (Object) -> Void) -> () -> Bool {
    { [weak object] in
        guard let object else { return false }
        body(object)
        return true
    }
}
