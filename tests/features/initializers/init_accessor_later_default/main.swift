var log: [String] = []

func mark<T>(_ label: String, _ value: T) -> T {
    log.append(label)
    return value
}

protocol Backing {
    func put(_ value: String)
    func get() -> String
}

final class MemBacking: Backing {
    var stored: String = ""
    func put(_ value: String) {
        log.append("put:\(value)")
        stored = value
    }
    func get() -> String { stored }
}

struct Empty {}

final class ModelLike {
    var name: String = mark("name", "init") {
        @storageRestrictions(accesses: _bd, initializes: _name)
        init(initialValue) {
            _bd.put(initialValue)
            _name = Empty()
        }
        get { _bd.get() }
        set { _bd.put(newValue) }
    }
    var middle: Int = mark("middle", 7)
    private var _name: Empty
    private var _bd: any Backing = mark("bd", MemBacking())

    init() {}

    init(name: String) {
        self.name = name
    }

    init(bd: any Backing) {
        self._name = Empty()
        self._bd = bd
    }
}

struct ValueLike {
    var tag: String = mark("tag", "v") {
        @storageRestrictions(accesses: _store, initializes: _tag)
        init(initialValue) {
            _store.put(initialValue)
            _tag = Empty()
        }
        get { _store.get() }
        set { _store.put(newValue) }
    }
    private var _tag: Empty
    private var _store: any Backing = mark("store", MemBacking())

    init() {}
}

func run() {
    log = []
    let a = ModelLike()
    print(a.name, a.middle, log.joined(separator: ","))

    log = []
    let b = ModelLike(name: "next")
    print(b.name, log.joined(separator: ","))

    log = []
    let c = ValueLike()
    print(c.tag, log.joined(separator: ","))
}

run()
