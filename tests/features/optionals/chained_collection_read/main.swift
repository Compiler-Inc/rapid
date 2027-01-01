public struct Item {
    public var values: [Int]
}
public struct Holder {
    public var item: Item?
}
@inline(never)
public func removing(_ input: Holder, at index: Int) -> Holder {
    var result = input
    result.item?.values.remove(at: index)
    if result.item?.values.isEmpty == true {
        result.item = nil
    }
    return result
}
print(removing(Holder(item: Item(values: [1])), at: 0).item == nil)
print(removing(Holder(item: Item(values: [1, 2])), at: 0).item!.values)
print(removing(Holder(item: nil), at: 1).item == nil)
