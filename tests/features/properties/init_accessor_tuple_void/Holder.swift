struct Holder {
    var storedPair: (Int, String)
    var storedNested: (Int, (String, Bool))
    var count: Int
    var writes: Int

    var pair: (Int, String) {
        @storageRestrictions(initializes: storedPair)
        init(v) {
            self.storedPair = v
        }
        get { storedPair }
        set {
            storedPair = newValue
            writes += 1
        }
    }

    var nested: (Int, (String, Bool)) {
        @storageRestrictions(initializes: storedNested)
        init(v) {
            self.storedNested = v
        }
        get { storedNested }
        set {
            storedNested = newValue
            writes += 1
        }
    }

    var trigger: Void {
        @storageRestrictions(initializes: count)
        init(v) {
            self.count = 1
        }
        get { () }
        set {
            count += 10
            writes += 1
        }
    }

    init(direct: (Int, String), nested: (Int, (String, Bool))) {
        self.writes = 0
        self.pair = direct
        self.nested = nested
        self.trigger = ()
    }

    init(conditional: Bool) {
        self.writes = 0
        self.storedNested = (0, ("", false))
        if conditional {
            self.storedPair = (1, "pre")
            self.count = 5
        }
        self.pair = (2, "post")
        self.trigger = ()
    }
}

struct VoidSetter {
    var hits: Int = 0
    var unit: Void {
        get { () }
        set { hits += 1 }
    }
}
