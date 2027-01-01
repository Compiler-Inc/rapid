print(numbers(Profile()), "|", words(Profile()))
var profile: Profile? = Profile(age: 0, ratio: -0.5, active: false, small: -128, nickname: "")
profile?.address = Address(street: "Long Harbour Road", number: 1200)
profile?.badge = Badge("gold")
if let current = profile {
    print(numbers(current))
    print(words(current))
    print(numbers(cleared(current)))
    print(words(cleared(current)))
}
profile?.badge = nil
print("after badge")
print(MemoryLayout<Int?>.size, MemoryLayout<Bool?>.size, MemoryLayout<Badge?>.size, MemoryLayout<Int8?>.size)
