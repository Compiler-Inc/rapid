let article = Article(title: "rivers")
print(line(article))
print(line(publish(article)))
print(line(Article(title: "", tags: [])))
let single: Tag = "abc"
print(single.text, single.weight)
var list: TagList = ["one", single]
list.add("three")
print(list.text, list.tags.count, list.pinned)
