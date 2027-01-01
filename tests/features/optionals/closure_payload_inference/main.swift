func sum(_ pointers: [UnsafePointer<Int>]) -> Int {
    pointers.reduce(0) { $0 + $1.pointee }
}

func isEmpty(_ pointer: UnsafePointer<Int?>) -> Bool {
    pointer.pointee == nil
}

func check() {
    let first: Int! = 16
    let second: Int! = 4
    let missing: Int! = nil
    let x = withUnsafePointer(to: first) { a in
        withUnsafePointer(to: second) { b in
            sum([a, b])
        }
    }
    print(x)
    print(withUnsafePointer(to: missing) { isEmpty($0) })
    print(withUnsafePointer(to: missing) { _ in 7 })
}

check()
