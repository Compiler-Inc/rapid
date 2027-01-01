let fetcher = Fetcher(prefix: "doc-")
for line in await fetchAll([8, -14, 12345], with: fetcher) {
    print(line)
}
print(try await fetcher.fetch(70))
print(await fetcher.size("seven!!"))
