print(await drain(4, nil))
print(await drain(3, .closed(7)))
print(await drain(2, .lost))
do { print(try await passOn(3)) } catch { print("thrown", error) }
