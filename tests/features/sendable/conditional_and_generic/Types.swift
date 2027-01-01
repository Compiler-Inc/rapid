@MainActor class ActorBase {
    var tag: Int
    init(_ tag: Int) { self.tag = tag }
}

class ActorChild: ActorBase {}

class UncheckedBox<T>: @unchecked Sendable {
    let value: T
    init(_ value: T) { self.value = value }
}

final class SendableSub<T: Sendable>: UncheckedBox<T>, Sendable {}

struct ImplicitLeaf {
    let number: Int
}

struct PairHolder<T: Sendable, U> {
    let first: T
    let second: U
}
extension PairHolder: Sendable where U: Sendable {}

struct NonCopyBox<T: ~Copyable>: ~Copyable {
    let value: T
}
extension NonCopyBox: Sendable where T: Sendable & ~Copyable {}

struct NonCopyLeaf: ~Copyable, Sendable {
    let value: Int
}

struct SuperWrap<T> {
    let item: T
}
extension SuperWrap: Sendable where T: ActorBase {}

class PlainObj {
    var x = 1
}

struct ObjTag<T> {
    let code: Int
}
extension ObjTag: Sendable where T: AnyObject {}

struct MetaWrap<T> {
    let metatype: T.Type
}
extension MetaWrap: Sendable where T: SendableMetatype {}

struct GenericActorHolder<T: ActorBase>: Sendable {
    let base: T
}

@MainActor struct MainGenericBox<T: Sendable> {
    nonisolated let value: T
}

struct OuterBundle: ~Copyable, Sendable {
    let pair: PairHolder<ImplicitLeaf, Int>
    let box: NonCopyBox<NonCopyLeaf>
    let wrapped: SuperWrap<ActorChild>
    let tag: ObjTag<PlainObj>
    let meta: MetaWrap<PlainObj>
    let sub: SendableSub<Int>
}

func requireSendable<S: Sendable>(_ value: S) -> S { value }

@MainActor
func makeAndReport() -> String {
    let child = ActorChild(7)
    let holder = requireSendable(GenericActorHolder(base: child))
    let mainBox = MainGenericBox(value: 19)
    let bundle = OuterBundle(
        pair: PairHolder(first: ImplicitLeaf(number: 3), second: 4),
        box: NonCopyBox(value: NonCopyLeaf(value: 5)),
        wrapped: SuperWrap(item: child),
        tag: ObjTag<PlainObj>(code: 9),
        meta: MetaWrap(metatype: PlainObj.self),
        sub: SendableSub(11)
    )
    return "\(holder.base.tag) \(mainBox.value) \(bundle.pair.first.number)+\(bundle.pair.second) \(bundle.box.value.value) \(bundle.wrapped.item.tag) \(bundle.tag.code) \(bundle.sub.value)"
}
