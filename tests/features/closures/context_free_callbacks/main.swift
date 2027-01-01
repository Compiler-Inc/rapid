let sum = makeSum("sample")
let other = makeSum(0)
print(sum(9), other(2))

let twice = makeDouble(true)
print(twice(7), twice(-6))

checkExits(0, early: true)
checkExits("value", early: false)
