import Foundation
import AppKit
@objc protocol Speaking {
    func speak()
    @objc optional func rest() -> String
    @objc optional func add(_ n: Int, to s: String) -> Int
    @objc optional var name: String { get }
    @objc optional var nick: String? { get }
    @objc optional subscript(i: Int) -> String { get }
    @objc optional static func make() -> Int
}
class Dog: NSObject, Speaking { func speak() {}; func rest() -> String { "" }; @objc class func two() {} }
let dog = Dog()
let speaker: any Speaking = dog
let kind: any Speaking.Type = Dog.self

let action = #selector(Dog.speak)
let responds = NSNumber.responds(to: action)
let answers = Dog.responds(to: action)
let instance = dog.responds(to: action)
let equal = Dog.isEqual(Dog.self)
let member = Dog.isKind(of: NSObject.self)
let sent = Dog.perform(#selector(Dog.two))
let made = dog.perform(#selector(Speaking.speak), with: 1)

let text = NSStringFromProtocol(Speaking.self)
let object = Speaking.self as Protocol
let copying: Protocol? = NSCopying.self
let conforms = Dog.conforms(to: Speaking.self)
let itself = Speaking.self

let rested = speaker.rest?()
let forced = speaker.rest!()
let added = speaker.add?(1, to: "")
let name = speaker.name
let nick = speaker.nick
let method = speaker.add
let item = speaker[1]
let created = kind.make?()
let own = dog.rest()
let chained = (speaker as (any Speaking)?)?.rest?()
let count = speaker.name?.count
let names = [speaker].compactMap { $0.name }
func use<T: Speaking>(_ x: T) -> (String?, String?) { (x.rest?(), x.name) }
let used = use(dog)
let delegate: (any URLSessionTaskDelegate)? = nil
let told: ()? = delegate?.urlSession?(.shared, task: URLSessionTask(), didCompleteWithError: nil)
let insets = NSEdgeInsets(top: 1, left: 2, bottom: 3, right: 4)
let range: NSRange = .init(location: 1, length: 2)
class Board: NSTextView { func level() -> Int { windowLevel() } }
func shift(_ board: Board) -> CGFloat { board.baselineDeltaForCharacter(at: 0) }
let objects = [NSNumber(value: 1), NSString()]
