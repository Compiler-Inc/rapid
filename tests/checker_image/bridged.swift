import Foundation
let text: CFString = NSString("a")
let back: NSString = text
let bytes: CFMutableData = NSMutableData()
let less: CFData = NSMutableData()
let data: NSData = bytes
func length(_ s: CFString) -> Int { CFStringGetLength(s) }
let a = length(NSMutableString("abc"))
let b = CFDataGetLength(NSData())
let c = [NSNumber(value: 1)].map { CFNumberGetType($0) }.count
let maybe: CFString? = NSString("b")
