import Foundation

let list = NSMutableArray(array: [1, 2, 3])
let calls = ofArray(list)
calls.add(4)
print(list.count, calls.has(4), calls.has(9))
calls.clear()
print(list.count)
print(ofText("abc")("def"))
print(once())

func rings() {
    let bell = Bell("ding")
    let (ring, quiet) = ofProtocol(bell)
    print(ring(2))
    quiet()
    apply(bell.quiet)
    print(bell.log)
    print(ofDynamic(bell)(1.5, "x") ?? "-", ofDynamic(bell)(1.5, nil) ?? "-")
}
rings()

func holds() -> (Int) throws -> String { throwing(Bell("dong")) }
do {
    let kept = holds()
    print(try kept(1))
    print(try kept(-1))
} catch { print("failed", (error as NSError).code) }
print(perhaps(nil) == nil)
print((try? perhaps(Bell("last"))?(7)) ?? "none")
