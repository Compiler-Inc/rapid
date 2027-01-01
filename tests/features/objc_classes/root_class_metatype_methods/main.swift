import Foundation

let cls: NSObject.Type = Worker.self
let missing: NSObject.Type? = nil

print(invoke(cls, "ping") ?? "nil")
print(invoke(cls, "noSuchMethod") ?? "nil")
print(invokeOptional(cls, "ping") ?? "nil")
print(invokeOptional(missing, "ping") ?? "nil")
print(invokeWith(cls, "echo:", "hi") ?? "nil")
print(isProxyType(cls))
print(bindPerform(cls)(NSSelectorFromString("ping"))?.takeUnretainedValue() as? String ?? "nil")
let direct = (NSClassFromString("Foundation.NSObject") as? NSObject.Type)?.responds(to: NSSelectorFromString("description"))
print(direct as Any)
