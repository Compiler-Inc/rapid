#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NSString *DetailKey NS_EXTENSIBLE_STRING_ENUM;
extern DetailKey const DetailName;
extern DetailKey const DetailKeyAlias;

typedef NSDictionary<DetailKey, NSString *> DetailFields;
typedef DetailFields DetailPairs;
NSInteger pairCount(DetailPairs *pairs);

NS_ASSUME_NONNULL_END
