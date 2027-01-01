import Shapes

#if WIDE
let seen = "the C options reach Swift"
#else
let seen = "only C sees the C options"
#endif

func describe(_ width: Int, _ height: Int) -> String {
    let box = make_box(width, height)
    return "\(box.width) x \(box.height), area \(area(box)), size \(MemoryLayout<Box>.size)"
}

func host() -> [Int] { [Int(this_host().kind), Int(HOST_NUMBER), MemoryLayout<Host>.size, unit] }
