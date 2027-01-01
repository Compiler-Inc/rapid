print(await words(["a", "b", "a"]).collect(), await words(["a", "b", "a"]).count(of: "a"))
print(await shout(["x", "yz"]), await pings(3))
do { print(try await failing(2).collect()) } catch { print("failed", error) }
print((try? await failing(3).count(of: 1)) as Any)
