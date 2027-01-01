print(outline(recipe(vegan: true, heat: .low(45))))
print(outline(recipe(vegan: false, heat: .high)))
print(outline(recipe(vegan: false, heat: .off)))
print(recipe(vegan: true, heat: .off).count)
