print(same(1, 1), same(1, 2), same(nil, nil), same(0, nil), same(nil, 0))
print(different("a", "a"), different("a", "b"), different(nil, nil), different("", nil))
print(isMissing(nil), isMissing(0), isFive(5), isFive(nil), isFive(6))
