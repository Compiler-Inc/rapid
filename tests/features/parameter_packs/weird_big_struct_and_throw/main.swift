// Parameter packs with heterogeneous structs, empty pack, nested generic pack forwarding
struct Vec3 { var x, y, z: Double }

func packLen<each T>(_ xs: repeat each T) -> Int {
    var c = 0
    for _ in repeat each xs { c += 1 }
    return c
}

func forwardTuple<each T>(_ t: (repeat each T)) -> (repeat each T) {
    (repeat each t)
}

func firstTwoSum<each T>(_ xs: repeat each T) -> Int {
    var sum = 0
    var idx = 0
    for v in repeat each xs {
        if idx < 2, let n = v as? Int { sum += n }
        else if let d = v as? Vec3 { sum += Int(d.x + d.y + d.z) }
        else if let s = v as? String { sum += s.count }
        idx += 1
    }
    return sum
}

func checkPack<each T>(_ xs: repeat each T) -> String {
    let t = forwardTuple((repeat each xs))
    return "\(packLen(repeat each t)):\(firstTwoSum(repeat each t))"
}

print(checkPack(10, 20, Vec3(x: 1, y: 2, z: 3), "abcd", 999))
print(checkPack(5))
print(checkPack("hi", "there", Vec3(x: 4, y: 5, z: 6)))
print(packLen())
