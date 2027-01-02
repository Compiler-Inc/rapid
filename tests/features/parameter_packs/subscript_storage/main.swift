struct Length {
    subscript<each T: CustomStringConvertible>(_ values: repeat each T) -> Int {
        var n = 0
        for value in repeat each values { n += value.description.count }
        return n
    }
}

let length = Length()
print(length[], length[1, "abc"], length[length[22, "ab"], true])
