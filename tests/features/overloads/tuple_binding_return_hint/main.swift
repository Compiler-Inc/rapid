let r = Resolver()
print(r.fetch(flag: true) as [String])
let (xs, ok) = r.fetch(flag: false)
print(xs, ok)
