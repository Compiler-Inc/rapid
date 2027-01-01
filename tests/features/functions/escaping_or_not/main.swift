let first = First { 1 }
print(first.kept?() ?? 0)
_ = Second { 2 }
print(inside { 3 })
