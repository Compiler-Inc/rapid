struct Cell<Element> {
    let base: UnsafePointer<Element>

    var pointee: Element {
        @_transparent unsafeAddress { base }
    }
}

struct MutableCell<Element> {
    let base: UnsafeMutablePointer<Element>

    var pointee: Element {
        unsafeAddress { UnsafePointer(base) }
        unsafeMutableAddress { base }
    }
}

struct Holder {
    let cell: Cell<Int>
    let value: Int

    var direct: Int {
        @_transparent unsafeAddress { cell.base }
    }
}

func runAddressors() -> String {
    var a = 41
    var b = 10
    let s1 = withUnsafePointer(to: &a) { ptr -> Int in
        let cell = Cell(base: ptr)
        let holder = Holder(cell: cell, value: 0)
        return cell.pointee + holder.direct
    }
    let s2 = withUnsafeMutablePointer(to: &b) { ptr -> Int in
        var mut = MutableCell(base: ptr)
        mut.pointee += 5
        return mut.pointee
    }
    return "\(s1) \(s2) \(b)"
}
