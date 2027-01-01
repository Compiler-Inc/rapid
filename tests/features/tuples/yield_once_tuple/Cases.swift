typealias WideRecord = (
    tag: UInt32,
    flags: UInt32,
    code: UInt,
    payload: UInt,
    extra: UInt
)

struct Holder<T> {
    var stored: WideRecord
    var item: T
    var record: WideRecord {
        _read {
            yield stored
        }
    }
}

struct QuadBox {
    var stored: (a: UInt32, b: UInt32, c: UInt, d: UInt)
    var value: (a: UInt32, b: UInt32, c: UInt, d: UInt) {
        _read {
            yield stored
        }
    }
}

struct TripleBox {
    var stored: (UInt, UInt, UInt)
    var value: (UInt, UInt, UInt) {
        _read {
            yield stored
        }
    }
}

struct PairBox {
    var pair: (key: Int, value: String)
    var entry: (key: Int, value: String) {
        _read {
            yield pair
        }
    }
}
