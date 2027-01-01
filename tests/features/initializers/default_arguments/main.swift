for banner in bannerSet() { print(show(banner)) }
print(show(Banner(border: true)))
print(show(Poster()))
print(show(smallPoster()))
print(show(Poster(banner: Banner("big", width: 500), note: "hang it high")))
