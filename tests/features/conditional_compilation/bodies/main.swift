let i = Info()
print(i.count, i.isMac, Info.name, i.f(1), i.f(5), i.opt ?? "nil", picked)
print(["a", "b", "c", "d", "e"].map(code), tupleSwitch(1, true), tupleSwitch(8, false), tupleSwitch(3, true))
print(t(.on), t(.off)); nothing(.on); nothing(.off)
func go() {
    let s: Base = Sub()
    s.run()
    print(s.log, s.only(), type(of: s).tag)
}
go()
print(collect([1, 2, 3]), empty())
