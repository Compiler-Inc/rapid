import Foundation

func describe(_ type: AnyClass) -> String {
    type.description()
}

func stored(_ type: AnyClass) -> String {
    let method = type.description
    return method!()
}

func accepts(_ type: AnyClass) -> Bool {
    type.isSubclass(of: NSString.self)
}

print(describe(NSString.self), stored(NSNumber.self))
print(accepts(NSString.self), accepts(NSNumber.self))
