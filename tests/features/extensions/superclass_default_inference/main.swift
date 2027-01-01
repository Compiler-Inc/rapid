class BaseItem {}
typealias ItemAlias = BaseItem

struct Holder<Base> {
    let base: Base
}

extension Holder where Base: BaseItem {
    static func make() -> BaseItem { BaseItem() }
    static func kindName() -> String { String(describing: Base.self) }
}

struct AliasHolder<Base> {
    let base: Base
}

extension AliasHolder where Base: ItemAlias {
    static func kindName() -> String { String(describing: Base.self) }
}

let item = Holder.make()
print(item is BaseItem)
print(Holder.kindName())
print(AliasHolder.kindName())
