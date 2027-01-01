import Foundation
setvbuf(stdout, nil, _IONBF, 0)
typealias Call = @convention(c) (UnsafeRawPointer, Selector, Int, Int) -> UnsafeRawPointer?
func poke(_ object: AnyObject, _ name: String, _ argument: Int = 0) {
    nonisolated(unsafe) let selector = NSSelectorFromString(name)
    guard let method = class_getInstanceMethod(object_getClass(object)!, selector) else { print("there is no", name); return }
    let call = unsafeBitCast(method_getImplementation(method), to: Call.self)
    let address = UInt(bitPattern: Unmanaged.passRetained(object).toOpaque())
    let done = DispatchSemaphore(value: 0)
    fputs("-- \(name)\n", stdout)
    Thread { _ = call(UnsafeRawPointer(bitPattern: address)!, selector, argument, 0); done.signal() }.start()
    done.wait()
}
let a = OnMain(n: 1)
for name in ["stored", "setStored:", "dyn", "setDyn:", "computed", "setComputed:", "short", "plain", "free", "freeVar", "failsAndReturnError:",
             "objectAtIndexedSubscript:", "setObject:atIndexedSubscript:", "inExtension", "extended"] { poke(a, name) }
poke(OnMain.self, "stat")
for name in ["initWithN:", "initWithM:", "init"] where name != "init" { poke(class_createInstance(OnMain.self, 0) as AnyObject, name) }
let b = Mixed()
for name in ["one", "none", "other", "v", "setV:", "pre"] { poke(b, name) }
poke(class_createInstance(OnOther.self, 0) as AnyObject, "f")
let c = Answers()
poke(c, "req"); poke(c, "maybe")
poke(Bare(), "x"); poke(class_createInstance(Bare.self, 0) as AnyObject, "init")
let block: @convention(block) () -> Void = { print("done", pthread_main_np()) }
let number: @convention(block) (Int, NSError?) -> Void = { n, e in print("done", n, e == nil) ; exit(0) }
poke(Later(), "laterWithCompletionHandler:", unsafeBitCast(block as AnyObject, to: Int.self))
poke(Later(), "laterNumberWithCompletionHandler:", unsafeBitCast(number as AnyObject, to: Int.self))
RunLoop.main.run(until: Date(timeIntervalSinceNow: 5))
