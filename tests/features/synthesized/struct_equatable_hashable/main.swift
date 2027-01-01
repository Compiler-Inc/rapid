let base = Address(number: 12, street: "mill lane", latitude: -4.5, gate: 3, listed: false)
var others = [base, base, base, base, base]
others[0].number = -12
others[1].street = "mill lane north"
others[2].latitude = 4.5
others[3].gate = nil
others[4].listed = true
print(sameAddress(base, base), others.map { sameAddress(base, $0) })
print(others.map { $0 != base })
let homes = others.map { Household(address: $0, members: ["ana", "leo"]) }
let copy = Household(address: others[3], members: ["ana", "leo"])
print(firstIndex(of: copy, in: homes), hashesAgree(copy, homes[3]))
print(firstIndex(of: Household(address: others[3], members: ["ana"]), in: homes))
print(Set(others).count, Set(others + [base, base]).count, Set(homes + homes).count)
