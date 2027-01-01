import Foundation

class Link: NSObject {
    @objc var attachedLink: Link?
}

func follow(_ start: AnyObject?) -> AnyObject? {
    var cursor = start
    cursor = cursor?.attachedLink
    return cursor
}

func inspect(_ item: AnyObject?) -> Link?? {
    item?.attachedLink
}

func erase(_ item: AnyObject?) -> AnyObject?? {
    item?.attachedLink
}

func promote(_ item: AnyObject?) -> Link??? {
    item?.attachedLink
}

let head = Link()
let tail = Link()
head.attachedLink = tail
print(follow(head) === tail, follow(tail) == nil, follow(nil) == nil)
print(inspect(tail)! == nil, inspect(NSObject()) == nil, inspect(nil) == nil)
print(erase(tail)! == nil, erase(NSObject()) == nil, erase(nil)! == nil)
print(promote(NSObject())! == nil, promote(nil) == nil)
