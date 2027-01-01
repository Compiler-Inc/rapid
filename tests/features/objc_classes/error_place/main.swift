import Foundation

for type in [Door.self, HeavyDoor.self, Key.self, SpareKey.self, Shelf.self, Gate.self, Portal.self] as [AnyClass] {
    print(NSStringFromClass(type))
    for line in methodTypes(type) { print(" ", line) }
}
print("class methods of", NSStringFromClass(Door.self))
for line in methodTypes(object_getClass(Door.self)!) { print(" ", line) }

let door = Door(), heavy = HeavyDoor()
print(use(door, "oak"), use(door, "jam"), door.log)
print(use(heavy, "iron"), use(heavy, "jam"), heavy.log)
print(use(Gate(), "low"), use(Gate(), "jam"))
print(use(Portal(), "high"), use(Portal(), "jam"))
print(useGeneric(heavy, "steel"), useGeneric(Portal(), "jam"))
for name in ["brass", "jam"] {
    do { print(try SpareKey(name: name).name, try Key(name: name).name) } catch { print("no key", (error as NSError).code) }
    do { print(try Shelf().contentsOfDirectory(atPath: name)) } catch { print("no shelf", (error as NSError).code) }
}

// As Objective-C calls them.
typealias ErrorPlace = AutoreleasingUnsafeMutablePointer<NSError?>?
typealias First = @convention(c) (AnyObject, Selector, ErrorPlace, NSString) -> ObjCBool
typealias Last = @convention(c) (AnyObject, Selector, NSString, ErrorPlace) -> ObjCBool
typealias Middle = @convention(c) (AnyObject, Selector, NSString, ErrorPlace, Int) -> ObjCBool
func code(_ object: AnyObject, _ name: String) -> (IMP, Selector) {
    let selector = NSSelectorFromString(name)
    return (class_getMethodImplementation(object_getClass(object), selector)!, selector)
}
for object in [door, heavy, Gate(), Portal()] as [NSObject] {
    for text in ["pine", "jam"] {
        var error: NSError?
        let (open, openName) = code(object, "openWithError:name:")
        print(unsafeBitCast(open, to: First.self)(object, openName, &error, text as NSString).boolValue, error?.code ?? 0)
        error = nil
        let (turn, turnName) = code(object, "turn:error:times:")
        print(unsafeBitCast(turn, to: Middle.self)(object, turnName, text as NSString, &error, text == "jam" ? -1 : 1).boolValue,
              error?.code ?? 0)
    }
}
for name in ["error:shut:", "sizeWithError:name:"] {
    let object: AnyObject = name == "error:shut:" ? door : Door.self
    var error: NSError?
    let (method, selector) = code(object, name)
    print(name, unsafeBitCast(method, to: First.self)(object, selector, &error, "jam").boolValue, error?.code ?? 0)
}
for name in ["lockError:error:", "hang:name:", "pushWitherror:name:", "pullErrors:name:", "swing:Error:"] {
    var error: NSError?
    let (method, selector) = code(door, name)
    print(name, unsafeBitCast(method, to: Last.self)(door, selector, "jam", &error).boolValue, error?.code ?? 0)
}
