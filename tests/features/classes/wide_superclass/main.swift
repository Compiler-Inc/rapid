let result = try! Reading<String>.combine(
    Reading(1), Reading(2), Reading(3), Reading(4),
    Reading(5), Reading(6), Reading(7), Reading("eight")
) { a, _, _, d, _, _, _, h in "\(a + d) \(h)" }
print(result.item)
print(wrap(29).reading.item)
