let long = Name(text: "a string that needs memory of its own")
print(lent(long), text()(long), size()(Owner(long)))
print(boxed(Int8.self)(Box(t: 3)), boxed(String.self)(Box(t: long.text)), all(Name.self)(Box(t: long)))
print([long, Name(text: "b")].map(text()), [Owner(long)].map(size()), call(boxed(Name.self), Box(t: long)))
weak var gone: Owner?
do { let owner = Owner(long); gone = owner; print(size()(owner)) }
print(gone == nil)
