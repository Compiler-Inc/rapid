import Foundation

print(text("a"), textBack("b" as CFString), object("c"), objectBack("d" as CFString), maybe(nil) as Any, maybe("e") as Any)
print(CFArrayGetCount(values([1, "two"])), CFDictionaryGetCount(table(["k": 1])), CFDataGetLength(bytes(Data([1, 2]))))
print(Array(bytesBack(bytes(Data([3, 4])))), placeBack(place(URL(string: "http://a.b/c")!)).path)
print(number(5), truth(true) === kCFBooleanTrue, CFErrorGetCode(failure(NSError(domain: "x", code: 9))))
print(forced("f" as NSString), listed(values(["g", "h"])))
