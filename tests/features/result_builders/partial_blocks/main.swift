let three = chain { 1; "two"; 3.5 }, one = chain { "only" }
print(three, one)
let on = false
print([Int] { 1; [2, 3]; if on { 4 }; if on { 5 } else { 6; 7 } }, [String] { "a" })
print(Pages(last: 4).body.value, Pages().body.value)
