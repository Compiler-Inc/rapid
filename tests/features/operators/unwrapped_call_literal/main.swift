let values = [7, 8, 9]
print(values.reversed().firstIndex(of: 9) == 0)
print(values.reversed().firstIndex(of: 7)! * 4)
print(3 * values.reversed().firstIndex(of: 8)!)
