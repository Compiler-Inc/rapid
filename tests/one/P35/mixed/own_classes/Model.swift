import Foundation
import CoreGraphics

final class Log { nonisolated(unsafe) static var lines: [String] = [] }
func note(_ s: String) { print(s) }
func note(_ i: Int) { print(i) }
func note(_ b: Bool) { print(b) }
func note(_ d: Double) { print(d) }
func note(_ r: CGRect) { print(r) }
func note(_ l: [String]) { print(l) }
func note(_ s: String?) { print(s ?? "nil") }
func note(_ i: Int?) { print(i ?? -99) }

@objc protocol Named { var title: String { get set }; var size: Int { get } ; @objc(isOpen) var open: Bool { get set } }
@objc protocol Maybe { @objc optional var hint: String { get }; @objc optional var total: Int { get set }; @objc optional var link: NSObject? { get } }

class Model: NSObject {
    @objc dynamic var count = 1
    @objc dynamic var text = "a"
    @objc dynamic var list: [String] = ["x"]
    @objc dynamic var frame = CGRect(x: 1, y: 2, width: 3, height: 4)
    @objc dynamic weak var friend: Model?
    @objc dynamic var next: Model?
    @objc dynamic var any: Any = 5
    @objc dynamic var made: ((Int) -> Int)?
    @objc(isHidden) dynamic var hidden = false
    @objc dynamic var watched = 0 { willSet { note("will \(newValue)") } didSet { note("did \(oldValue)") } }
    @objc dynamic var half: Int { get { note("get half"); return count / 2 } set { note("set half"); count = newValue * 2 } }
    @objc dynamic private(set) var readOnly = 9
    @objc dynamic class var shared: Model { note("shared"); return one }
    nonisolated(unsafe) static let one = Model()
    nonisolated(unsafe) static var number = 3
    @objc dynamic class var level: Int { get { number } set { number = newValue } }
    @objc dynamic subscript(i: Int) -> String { get { "\(i):\(text)" } set { text = "\(newValue)@\(i)" } }
    @objc dynamic subscript(k: String) -> Int { get { k.count + count } set { count = newValue + k.count } }
    @objc dynamic var kind: Kind = .low
}
@objc enum Kind: Int { case low = 1, high = 7 }
class Sub: Model {
    override var count: Int { get { note("sub get"); return super.count } set { note("sub set"); super.count = newValue + 100 } }
}
class Door: NSObject, Named, Maybe {
    var title = "door"; var size: Int { 7 }; var open = true
    var hint: String { "push" }; var total = 4
}
class Bare: NSObject, Maybe {}
extension Model {
    @objc var added: Int { get { count + 1 } set { count = newValue - 1 } }
    @objc class var addedClass: String { "class" }
}
class Holder { var model = Model() }
struct Pair { var model = Model() }
