let a = A(), b = B(), c = C(), d = D(), e = E(), view = View()
for x in [wider(nil, b), wider(a, b), narrower(nil, b), narrower(c, b), siblings(c, d), siblings(nil, d),
          cousins(nil, e)!, three(nil, nil, d), three(nil, c, d), view.high(nil), view.high(e)] {
    print(x.name, terminator: " ")
}
print(picked(b, c).name)
print(member(nil, d), noPlace(c, d), view.low(nil), view.low(d))
print(counted(c, d).map(\.name))
