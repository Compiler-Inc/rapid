@inline(never)
func mutateInner(_ s: inout ArraySlice<Int>) {
    let si = s.startIndex
    s[si] &+= 100
    s.swapAt(si, s.endIndex - 1)
}

@inline(never)
func mutateOuter(_ a: inout [Int], _ from: Int, _ to: Int) {
    var sl = a[from..<to]
    let copy = sl
    mutateInner(&sl)
    print("sl=\(Array(sl)) copy=\(Array(copy))")
    var i = from
    for v in sl {
        a[i] = v
        i += 1
    }
}

func run() {
    var arr = [10, 20, 30, 40, 50, 60, 70]
    let orig = arr
    mutateOuter(&arr, 2, 5)
    print("arr=\(arr) orig=\(orig)")

    let sl1 = arr[1..<6]
    let sl2 = sl1[3..<5]
    print("sl2_start=\(sl2.startIndex) sl2_end=\(sl2.endIndex) sl2=\(Array(sl2))")
}

run()
