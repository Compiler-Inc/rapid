import Foundation

final public class Operation {
    public func run() -> Int { 1 }
}

final private class SubOperation: Foundation.Operation, @unchecked Sendable {
    var ran = false
    override func main() {
        ran = true
    }
}

public func runQualifiedSuperclass() -> (Int, Bool) {
    let local = Operation()
    let sub = SubOperation()
    sub.main()
    return (local.run(), sub.ran)
}
