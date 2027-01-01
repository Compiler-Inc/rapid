let urls = makeURLs()
let entries = makeEntries()
print(urls["home"]?.host ?? "-")
print(entries["a"]?.flag ?? false, entries["a"]?.url.host ?? "-")
