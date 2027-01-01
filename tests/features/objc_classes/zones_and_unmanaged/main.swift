import Foundation

let card = Card(title: "ace")
print(copied(card), canCopy(card), canCopy(3), isLending(card))
for name in ["copyWithZone:", "mutableCopyWithZone:", "lent:", "region"] {
    let method = class_getInstanceMethod(Card.self, NSSelectorFromString(name))
    print(name, method.flatMap { method_getTypeEncoding($0) }.map { String(cString: $0) } ?? "none")
}
let word: NSString = "long enough"
print(card.perform(NSSelectorFromString("lent:"), with: word)?.takeUnretainedValue() as? String ?? "nil")
print(card.perform(NSSelectorFromString("lent:"), with: "abc" as NSString)?.takeUnretainedValue() as? String ?? "nil")
let shapes = NSProtocolFromString("M.Lending") ?? NSProtocolFromString("_TtP1M7Lending_")
var count: UInt32 = 0
if let shapes, let list = protocol_copyMethodDescriptionList(shapes, true, true, &count) {
    for i in 0..<Int(count) { print(NSStringFromSelector(list[i].name!), String(cString: list[i].types!)) }
}
