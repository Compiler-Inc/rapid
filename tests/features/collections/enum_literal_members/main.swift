_ = Batch { buffer in
    let part = buffer.cells[0...1]
    print([.word("x"), .word("z")].contains(where: part.contains))
    buffer.add([.space, .word("y")] + Array(part), at: 0)
    buffer.add(part, at: 1)
    buffer.add(.space, at: 2)
    print(buffer.hasSpace())
}
