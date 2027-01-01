var seen = 0
print(lent { seen += 1; return seen })
print(lentTwice { $0 * 2 })
print(nothingFits({ $0 > 4 }, [1, 2]), nothingFits({ $0 > 1 }, [1, 2]))
