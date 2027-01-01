for age in [-5, 0, 1, 12, 13, 19, 20, 21, 29, 30, 50, 51, 900] {
    print(age, band(age))
}
for n in [1, 2, 3, 4, 11, 12, 21, 113, 122] {
    print("\(n)" + suffix(n))
}
print(kind("e"), kind("x"), kind("7"), kind("!"), kind("Q"))
print(wind(0), wind(0.5), wind(7.99), wind(8), wind(-2))
print(describe(-128), describe(-1), describe(9), describe(23), describe(127), separator: ", ")
