var jazz: Station? = Station(name: "jazz")
var news: Station? = Station(name: "news")
var room = RadioRoom(radios: [Radio(id: 7), Radio(id: 80)], favorite: nil)
print(room.listen())
room.tune(to: jazz)
print(room.listen())
room.radios[1].station = news
jazz?.volume = -1
let copy = room
print(room.listen())
jazz = nil
print(room.listen(), copy.favorite == nil)
room.tune(to: news)
print(room.listen())
news = nil
print(room.listen())
print(room.radios[0].plays, room.radios[1].plays)
