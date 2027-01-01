func rxTypes() {
    print(type(of: /(a)|(b)/), type(of: /(x)?y/), type(of: /((a)*)?/), type(of: /(?:(a)|b)*/), type(of: /(?=(a))a/), type(of: /[(]\((c)/), type(of: /(a){0}/), type(of: /(a){0,3}/), type(of: /(a){1,}/))
    print(type(of: #/(?i)(a)/#), type(of: #/(?x) (a) # (b)/#), type(of: #/a/b(c)/#), type(of: /((((a))))/), type(of: /(?<n>a)|(?<m>b)/), type(of: /\Q(\E(a)/))
    print(type(of: #/
        (?<first> \w+ )  # a (comment)
        \s
        (\d+)?
        /#))
}
