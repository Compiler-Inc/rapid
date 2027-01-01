import Foundation

let outer = NSLock()
let inner = NSRecursiveLock()
let value = perform(outer) {
    perform(inner) { 17 }
}
print(value)
if outer.try() {
    print("available")
    release(outer)
}
inner.lock()
release(inner)
