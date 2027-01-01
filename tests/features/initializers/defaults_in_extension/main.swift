var request = Request(address: "home")
print(request.address, request.size)
request.address = "about"
print(request.path, Request(address: "x", size: 5, scale: 1).size)
