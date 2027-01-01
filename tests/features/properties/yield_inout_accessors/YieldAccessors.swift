protocol BaseItem {
    var value: Int { get set }
}

protocol SubItem: BaseItem {
    var tag: Int { get set }
}

protocol ExtraItem {}

typealias CombinedItem = any BaseItem & SubItem

struct ConcreteItem: SubItem, ExtraItem {
    var value: Int
    var tag: Int
}

struct ExistentialHolder {
    var combined: any BaseItem & SubItem
    var narrow: any SubItem
    var triple: any BaseItem & ExtraItem & SubItem
    var optionalCombined: (any BaseItem & SubItem)?

    var asSub: any SubItem {
        get { combined }
        _modify { yield &combined }
    }

    var asCombined: any BaseItem & SubItem {
        get { narrow }
        _modify { yield &narrow }
    }

    var asAliased: CombinedItem {
        get { narrow }
        _modify { yield &narrow }
    }

    var asPair: any ExtraItem & SubItem {
        get { triple }
        _modify { yield &triple }
    }

    var asOptSub: (any SubItem)? {
        get { optionalCombined }
        _modify { yield &optionalCombined }
    }
}

protocol KeySpec {
    associatedtype Element
}

struct IntKey: KeySpec {
    typealias Element = Int
}

struct AltIntKey: KeySpec {
    typealias Element = Int
}

struct GenericStore<K: KeySpec> {
    var stored: K.Element

    subscript<U: KeySpec>(_: U.Type) -> U.Element where U.Element == K.Element {
        get { stored }
        _modify { yield &stored }
    }
}

protocol ValueBox {
    associatedtype Item
    var item: Item { get set }
}

struct IntBox: ValueBox {
    var item: Int
}

extension ValueBox where Self == IntBox {
    var directInt: Int {
        get { item }
        _modify { yield &item }
    }
}
