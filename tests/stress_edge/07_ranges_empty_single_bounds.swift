@inline(never) func id<T>(_ x: T) -> T { x }

func sumRange(_ r: Range<Int>) -> Int {
    var s = 0
    for x in r { s &+= x }
    return s
}
func sumClosed(_ r: ClosedRange<Int>) -> Int {
    var s = 0
    for x in r { s &+= x }
    return s
}

let r0 = id(0)..<id(0)
let r5 = id(5)..<id(5)
let c5 = id(5)...id(5)
let rmax = id(Int.max)..<id(Int.max)
let rmin = id(Int.min)..<id(Int.min)
let cmax = id(Int.max)...id(Int.max)
let cmin = id(Int.min)...id(Int.min)
let ctop = (id(Int.max) - 2)...id(Int.max)
let cbot = id(Int.min)...(id(Int.min) + 2)

print("empty:\(r0.isEmpty),\(r5.isEmpty),\(rmax.isEmpty),\(rmin.isEmpty)")
print("counts:\(r0.count),\(r5.count),\(c5.count),\(cmax.count),\(cmin.count),\(ctop.count),\(cbot.count)")
print("sums:\(sumRange(r0)),\(sumRange(r5)),\(sumClosed(c5)),\(sumRange(rmax)),\(sumRange(rmin))")
print("cmax_sum:\(sumClosed(cmax)) cmin_sum:\(sumClosed(cmin))")
print("ctop_sum:\(sumClosed(ctop)) cbot_sum:\(sumClosed(cbot))")
print("contains:\(c5.contains(5)),\(r5.contains(5)),\(cmax.contains(Int.max)),\(cmin.contains(Int.min))")
