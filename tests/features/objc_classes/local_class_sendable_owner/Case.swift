struct Failure: Error { let code: Int32 }

func runWithSendable(_ body: @Sendable @escaping () -> Int32) throws(Failure) -> Int32 {
    final class Box {
        let work: @Sendable () -> Int32
        init(_ work: @Sendable @escaping () -> Int32) {
            self.work = work
        }
    }
    let box = Box(body)
    let value = box.work()
    if value < 0 { throw Failure(code: value) }
    return value
}
