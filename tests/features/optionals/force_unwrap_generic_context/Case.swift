struct Store {
    let raw: UInt8
    func read<T: FixedWidthInteger>(at offset: Int, flag: Int = 0, as: T.Type = T.self) -> T? {
        offset == 0 ? T(raw) : nil
    }
}

struct SliceView {
    let store: Store
    subscript(position: Int) -> UInt8 {
        return self.store.read(at: position)!
    }
}

func run() {
    let v = SliceView(store: Store(raw: 77))
    print(v[0])
}
