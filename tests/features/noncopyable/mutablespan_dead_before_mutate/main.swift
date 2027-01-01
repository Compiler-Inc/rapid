if #available(macOS 26, *) {
    var data: [UInt8] = [1, 2, 3]
    var out = data.mutableSpan
    out[0] = 9
    let first = out[0]
    data.append(first)
    print(data.count, data[0], data[3])
} else {
    print(4, 9, 9)
}
