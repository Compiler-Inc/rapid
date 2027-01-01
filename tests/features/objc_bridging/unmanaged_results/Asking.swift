import Foundation

// The object that was asked lives until the pool ends: its answer may be a part of it.
func ask(_ name: String) -> Unmanaged<AnyObject>? {
    let teller: NSObject = Teller(name)
    return teller.perform(Question.telling)
}

func askWith(_ name: String, _ more: NSString) -> Unmanaged<AnyObject>? {
    let teller: NSObject = Teller(name)
    return teller.perform(Question.adding, with: more)
}

func answer(_ given: Unmanaged<AnyObject>?) {
    print("asked")
    if let given { print(given.takeUnretainedValue()) }
}

func checkAll() {
    autoreleasepool { answer(ask("one")) }
    autoreleasepool { answer(askWith("two", "more")) }
    print("done")
}
