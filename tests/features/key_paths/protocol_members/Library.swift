import Foundation

struct SampleError: Error, LocalizedError {
    var errorDescription: String? { "sample-error" }
}

extension Error {
    var extraCode: Int {
        get { 9 }
        set { _ = newValue }
    }
}

func countPath<E>() -> KeyPath<any Collection<E>, Int> { \.count }
func emptyPath<E>() -> KeyPath<any Collection<E>, Bool> { \.isEmpty }

func runLibrary() {
    let items: [any CustomStringConvertible] = [42, "ok"]
    let kpDesc: KeyPath<any CustomStringConvertible, String> = \.description
    print("csc:", items.map(\.description), kpDesc == otherDescPath())

    var err: any Error = SampleError()
    let kpErr: KeyPath<any Error, String> = \.localizedDescription
    print("err:", err[keyPath: kpErr], kpErr == otherErrPath())
    let kpErrMut: WritableKeyPath<any Error, Int> = \.extraCode
    err[keyPath: kpErrMut] = 15
    print("errMut:", err[keyPath: kpErrMut])

    let colls: [any Collection<Int>] = [[1, 2, 3], [Int]()]
    print("coll:", colls.map(\.count), colls.map(\.isEmpty))

    let c1: any Collection<String> = ["x", "y"]
    let c2: any Collection<Int> = [Int]()
    let kpCnt: KeyPath<any Collection<String>, Int> = countPath()
    let kpEmp: KeyPath<any Collection<Int>, Bool> = emptyPath()
    print("genColl:", c1[keyPath: kpCnt], c2[keyPath: kpEmp])

    let nsObj: any NSObjectProtocol = ObjCNode("alpha")
    print("ns:", nsObj[keyPath: \.description])
}
