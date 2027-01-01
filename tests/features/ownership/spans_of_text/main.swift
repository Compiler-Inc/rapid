if #available(macOS 26.0, iOS 26.0, *) {
    print(direct("abc"), direct("a string that is longer than fifteen bytes"))
    print(kept("hello world".dropFirst(4)))
    print(ofTemporary())
    print(each(["a", "bc", "a string that is longer than fifteen bytes"]))
    var label = Label(name: "xyz")
    label.name += "!"
    print(label.total())
}
