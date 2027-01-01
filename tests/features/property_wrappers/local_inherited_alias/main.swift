import Core
func read() -> Int {
    final class Local: Entity {
        @Cell var value = 7
    }
    let item = Local()
    let slot: Slot<Local, Int> = item.$value
    return slot.wrappedValue
}
print(read())

func call(_ body: () -> Int) -> Int { body() }
func readInClosure() -> Int {
    call {
        final class Nested: Entity {
            @Cell var value: Int = 9
        }
        let slot: Slot<Nested, Int> = Nested().$value
        return slot.wrappedValue
    }
}
print(readInClosure())
