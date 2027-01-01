let words = [WordRecord(text: "hi"), WordRecord(text: "world")]
let builder = Holder<WordRecord>.Builder(items: words)
let w = builder.visit(using: LenMeasure()) { _, pos in
    return pos != nil
}
let s = builder.visitAlt(using: DoubleMeasure()) { pos in
    return pos >= 0
}
let leaf = Holder<WordRecord>.LeafRef(item: Holder<WordRecord>.Wrap(value: words[1]))
let l = leaf.read { $0.child.tag.value }
let node = Holder<WordRecord>.Node(tag: IntTag(value: 9))
let nl = node.readLeaf(Holder<WordRecord>.Wrap(value: words[0])) { $0.child.tag.value }
let ni = node.readInner { $0.child.tag.value }
print(w, s, l, nl, ni)
