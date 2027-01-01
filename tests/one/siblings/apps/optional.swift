struct S { var r: Row?; var k: Key? = nil; var list: [Row] = [] }
func run() { var s = S(); s.r = Row(id: 1, name: "o"); s.list.append(s.r!); print(s.r?.name ?? "none", s.list.count, s.k == nil) }
