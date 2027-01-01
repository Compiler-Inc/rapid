class E: D { override func h() -> String { "E.h" } }
class G: F { override func h() -> String { "G.h" } }
print(here()); print(F(x: 1).n, F(y: 1).n, F(f: 1).h(), G(f: 1).h(), G(x: 2).n); print(B(x: 1).n, B(y: nil).n, CC(x: 1).n, D(x: 1).n, CC(q: 1).h(), D(d: 1).h(), D(d: 1).g(), E(r: 3).h(), E(r: 3).g())
