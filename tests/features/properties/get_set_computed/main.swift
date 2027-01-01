var station = Station(
    name: "roof",
    inside: Thermometer(celsius: 20, offset: 3),
    outside: Thermometer(celsius: -5, offset: -2)
)
print(station.inside.fahrenheit, station.outside.fahrenheit)
print(station.inside.reading, station.outside.reading)
warmUp(&station)
print(station.inside.celsius, station.outside.celsius)
station.both = (212, -40)
print(station.inside.celsius, station.outside.celsius, station.name)
station.inside.reading = 50
print(station.inside.celsius, station.both.0)
