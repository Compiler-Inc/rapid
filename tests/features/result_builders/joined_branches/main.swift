print(tool(true).name, tool(false).name)
let on = false
print(made { if on { Saw() } else { Axe() } }, made { Saw() })
print(Page().empty, Page().full, Page()[3], Page().total())
