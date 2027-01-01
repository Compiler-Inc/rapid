let gs = [Group(rows: [[Leaf(true), Leaf(false)], [Base(true)]])]
let leaves = [Leaf(true), Leaf(false)]
print(gather(groups: gs).count, countSeq(leaves), countBase(leaves), countOpt(leaves))
