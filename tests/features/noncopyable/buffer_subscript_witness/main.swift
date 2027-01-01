var arr = [9, 3, 7, 1, 5, 8, 2, 6, 4]
arr.withUnsafeMutableBufferPointer { buf in
    buf._insertionSort(within: buf.startIndex..<buf.endIndex, by: <)
}
print(arr.map(String.init).joined(separator: ","))
