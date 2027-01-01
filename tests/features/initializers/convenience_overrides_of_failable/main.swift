class D: B { override func k() -> String { "D.k" } }
print(here()); print(B(o: nil).n, B(f: 1).n, B(t: 1).n, B(a: 1).g(), D(a: 3).g(), D(a: 3).k(), D(o: O()).n)
