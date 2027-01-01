func total<C: Container>(_ c: C) -> C.Item where C.Item: Numeric { c.all.reduce(0, +) }
func count<C: Container>(_ c: C) -> Int { c.all.count }
