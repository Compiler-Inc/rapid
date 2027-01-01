let entries = [Entry(id: 1, title: "a"), Entry(id: 2, title: "b")]
print(summaries(entries), entries[0] == entries[1], Set(entries + entries).count)
