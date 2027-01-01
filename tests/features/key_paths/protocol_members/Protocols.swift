import Foundation

protocol Store {
    var refined: Int { get }
    var val: Int { get set }
    subscript(offset: Int) -> Int { get set }
    subscript(pair a: Int, _ label: String) -> Int { get set }
}

protocol Refined: Store {
    var refined: Int { get set }
}

extension Store {
    var extRead: Int { val + 10 }
    subscript(tag s: String) -> Int {
        get { val + s.count }
        set { val = newValue - s.count }
    }
}

protocol Bag<Item> {
    associatedtype Item
    var size: Int { get }
    subscript(at i: Int) -> Item { get set }
}

struct ArrayBag<Item>: Bag {
    var items: [Item]
    var size: Int { items.count }
    subscript(at i: Int) -> Item {
        get { items[i] }
        set { items[i] = newValue }
    }
}

protocol ClassMeter: AnyObject {
    var count: Int { get set }
    subscript(step: Int) -> Int { get set }
}

final class Meter: ClassMeter {
    var count: Int
    init(_ count: Int) { self.count = count }
    subscript(step: Int) -> Int {
        get { count + step }
        set { count = newValue - step }
    }
}

class BaseBox: Store {
    var stored: Int
    var computed: Int {
        get { stored + 1 }
        set { stored = newValue - 1 }
    }
    var refined: Int { stored }
    var val: Int {
        get { stored }
        set { stored = newValue }
    }
    init(_ stored: Int) { self.stored = stored }
    subscript(offset: Int) -> Int {
        get { stored + offset }
        set { stored = newValue - offset }
    }
    subscript(pair a: Int, _ label: String) -> Int {
        get { stored + a + label.count }
        set { stored = newValue - a - label.count }
    }
}

struct Item: Refined {
    var refined: Int
    var val: Int
    subscript(offset: Int) -> Int {
        get { val + offset }
        set { val = newValue - offset }
    }
    subscript(pair a: Int, _ label: String) -> Int {
        get { val + a + label.count }
        set { val = newValue - a - label.count }
    }
}

protocol Replaceable {
    var id: Int { get }
    init(_ id: Int)
}

extension Replaceable {
    var current: Int {
        get { id }
        set { self = Self(newValue) }
    }
}

nonisolated(unsafe) var tokenDrops = 0

final class Token: Replaceable {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { tokenDrops += 1 }
}

final class ObjCNode: NSObject {
    let label: String
    init(_ label: String) { self.label = label }
    override var description: String { "ObjCNode(\(label))" }
}

struct Holder {
    var bag: any Bag<Int>
    var store: any Store
}

func otherSubPath() -> WritableKeyPath<any Store, Int> { \.[3] }
func otherExtSubPath() -> WritableKeyPath<any Store, Int> { \.[tag: "hi"] }
func otherRefinedPath() -> WritableKeyPath<any Refined, Int> { \.refined }
func otherDescPath() -> KeyPath<any CustomStringConvertible, String> { \.description }
func otherErrPath() -> KeyPath<any Error, String> { \.localizedDescription }
